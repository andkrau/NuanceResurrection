# DVD player mode (NUON DVD player firmware)

Nuance can play DVD-Video disc images with the firmware of a real NUON DVD player, the Samsung
DVD-N501: the player's own application draws its menus, its presentation engine (PE) decodes the
disc, and Nuance models the hardware below them. This document describes how to use it and what
was learned about the firmware and the hardware it drives.

## Using it

1. Get the N501 flash image: the 2 MB AT49BV1614 flash (board location NIC11) as the NUON reads it
   at `$F0000000`. It can be taken from Samsung's firmware update disc (see *The firmware ROM*).
2. Name it in `nuance.cfg`:

   ```
   [PlayerROM]
   c:/nuon/dvd-n501.nic11
   ```

3. Load a DVD-Video disc image (`.iso`, or anything Nuance unpacks to one). A disc with a
   `VIDEO_TS` directory and no `NUON` directory starts the player instead of a game. Loading the
   ROM file itself starts the player without a disc.

The player keeps its settings (menu language, parental level and password, TV type and so on) in a
file next to the ROM, `<rom>.nv`, the 256 byte EEPROM of the board. Without one it starts with the
HAL's factory defaults. Game saves in `FlashEEPROM.bin` are not touched: while the player runs,
the flash shows the ROM and the save contents stay aside.

Only discs without CSS play: decrypted copies, or discs authored without encryption.

### Controls

The player takes the NUON controller, so Nuance's controller mapping drives it:

| Button | Player |
|---|---|
| D-pad | move in menus |
| A | select |
| START | pause / play |
| NUON | the player's NUON menu (enhanced disc, applications) |

The IR remote is not modelled yet (see *Not done yet*).

### Test discs

Two scripts in `tools/dvd` author small NTSC test discs with ffmpeg, dvdauthor, spumux and
genisoimage (`make-test-dvd.sh`, `make-menu-dvd.sh`):
a 30 s title (test pattern with a timecode, 1 kHz AC-3 tone, chapters at 0:10 and 0:20), and a
disc with a two-button menu leading to two titles. They play from boot to end, with picture and
sound, and the menu is driven with DOWN and A.

## The firmware ROM

Samsung's update disc (`NUON.CD`, a NUONROM-DISK with `nuon.n16` and a signed `nuon.run`) carries
the whole flash. The updater's data section holds, at offset `$B04`, a 2 MB image that it erases
and writes to `$F0000000` in one segment (its segment table is at the end of the data section,
`$80012024-$80212024`), followed by its own 32-bit YCrCb status screens. After an update the chip
holds exactly that image. It is a different release from the `dvd-n501_xaa_ver1.2.nic11` dump
MAME lists.

Layout:

| Flash | Contents |
|---|---|
| `$F0000000` | MPE boot stub, then DRAM and clock setup at `$F0000800` |
| `$F0000CC0` | BIOS data (copied to `$80780000`), names `hal`, `pe`, `target` |
| `$F0004200` | boot: copies the BIOS jump table (`$F00045C0` → `$80000000`) and the BIOS (`$F0006060`, `$1D414` bytes → `$80785000`), BIOS ROM version 1.3.52.00 |
| `$F0030000` | NUONROM-DISK directory; entries' offsets count from the directory |
| `$F0040000` | `hal`: Samsung HAL 1.3.52.00 (COFF, plain, keeps its source file names) |
| `$F0060000` | `pe`: VM Labs Presentation Engine 1.3.51.00 (COFF) |
| `$F00B0000` | `target`: Samsung's player application (COFF, about 820 KB of code) |
| `$F0120000` | `ui.dat`: the player's menus (149 files) |

COFF sections with flag `$00010000` hold raw deflate streams; their header size is the stored size
(the real BIOS loader at `$8079D85C` inflates them). `ui.dat` starts with `[4][0][end of names]`,
then 12-byte entries (name offset, data offset, size) up to the first name; bit 31 of the size marks
a zlib stream stored as `[length][stream]`. Its files: `.npx` images (720x480, 8-bit, palette named
in the header), `.nct` palettes (one byte, then 256 x Y, Cr, Cb, A), `.npg` pages, `.bbo` UI
scripts (`BOBO` bytecode), `.stg` strings (English, French, Spanish), `.ufn` fonts.

Real boot: the BIOS loads `hal` from the ROM and calls its init, then `$80006018` and
`$80006088`/`$80006090`, loads `target` and jumps to it. `target` calls `LoadPE`, and the BIOS
routine at `$F00044F0` loads `pe` from the ROM.

## How Nuance runs it

Nuance keeps its own BIOS. `ResolveGameFile` returns the ROM for a video disc, `LoadNuonRomFile`
boots `target` from it (`player_rom.cpp`), and `LoadPE` loads the ROM's `pe`. The HAL is not run:
its jump table at `$80006000` goes to the emulator's HAL model (`hal_n501.cpp`), which stands for
the chips it drives. What the player needed besides:

- the flash at `$F0000000` showing the ROM: the player asks `FileIoctl(fd, $30000, &address)` for
  the flash address of `/rom/ui.dat` (default `$F0120000`) and reads its menus from there with
  linear DMA;
- `/rom/<name>` files from the ROM directory;
- the default display the BIOS sets up before a program starts (`VidConfig(NULL, NULL, NULL)`);
- `FindName` (the player looks for `app` entries in `/`: none);
- the BIOS settings calls, which the real BIOS passes to the HAL;
- the PE's video and drive hardware below (see *Presentation engine*).

## HAL

Entry names are VM Labs' (`hal.dis` in the repository root lists them; the PE build differs but
the table layout is the HAL API). The N501 HAL's own table is in `romtext` at `$80760100` and is
copied to `$80006000` at init.

Modelled:

| Entries | Model |
|---|---|
| `SIGETSETTING`, `SISETSETTING`, `SIGETSETTINGLENGTH`, `SILOADSETTINGS`, `SISTORESETTINGS`, `SILOADDEFAULTSETTINGS`, `SIGETSTATUS` | settings image and EEPROM (below) |
| `NVREAD`, `NVWRITE`, `NVGETSIZE`, `NVGETSTATUS` | 256 byte EEPROM in `<rom>.nv` |
| `TRAYGETSTATUS` | 2, closed (1 open, 3 opening, 4 closing) |
| `TRAYNUMOFDISC` | 1 |
| `DRIVEGETDETECTEDDISKTYPE` | 0 for a DVD, -2 without a disc (1 dual layer DVD, 2 CD, 3 video CD) |
| `DRIVEDETECTDISKTYPE`, `DRIVEGETSTATUS` | done, ready (0; >0 is busy) |
| `DRIVECONTROL` | command 4 (5 bytes of CD subcode Q) gives `$FF`, as a DVD does |
| `DRIVESEEKPHYSICAL` | DVD sectors through the CDI (PE support, below) |
| `HALGETTIMER`, `HALSETUP` | the PE's clock (from #124) |

Every other entry answers 0 and is reported once on stderr.

### Settings

32 settings (`sis` 0-31) live in a 156 byte image; the N501 HAL's layout (length, offset):

```
 0: 4 $00   1: 4 $0C   2: 1 $10   3: 1 $11   4: 1 $12   5: 1 $13   6: 1 $14   7: 1 $15
 8: 6 $18   9: 6 $1E  10: 2 $24  11: 2 $26  12: 2 $28  13: 2 $2A  14: 1 $2C  15: 1 $2D
16: 2 $2E  17: 2 $30  18: 2 $32  19: 2 $34  20: 2 $36  21: 4 $38  22: 2 $3C  23: 80 $40
24: 2 $90  25: 2 $92  26: 1 $16  27: 1 $17  28: 1 $3E  29: 4 $94  30: 2 $98  31: 2 $9A
```

Image bytes 4-143 are EEPROM bytes 16-155 (`NVREAD(buf + 4, 16, 140)`); the HAL sets bytes 0-3
(`$00000100`) and 144-155 itself. Defaults (`$807704F8`): `$08`=12, `$09`=`$88`, `$0C`-`$0F`=0,
`$10`=0, `$11`=15, `$12`=`$30`, `$13`=0, `$14`=1, `$15`-`$17`=0, `$24`='en', `$26`=0, `$28`='US',
`$2A`=15, `$2C`=0, `$2D`=2, `$2E`=`$4800`, `$30`=`$FFFF`, `$32`=0, `$34`=`$FFFF`, `$36`=0,
`$38`='9999' (the parental password, EEPROM `$44`), `$3C`=`$FFFF`, `$3E`=0; the rest `$FF`. A
blank EEPROM makes the player ask for the parental password at every disc.

The BIOS settings calls (137-142, 148) pass through to these; setting numbers with `$71` in the
top byte are the BIOS's own.

### IR remote (not modelled)

`IRSETMODE`/`IRGETMODE` keep a mode (the PE uses 1), `IRGETSTATUS` returns 1 when a key is
waiting, `IRGETKEY(buf)` stores a 16-bit code (customer byte, key byte) and returns 0, or -1.
The PE logs `IR_Mgr: IR Key = %02x %02x` and passes the code on as a control event.

## Presentation engine

### PE API

The PE's API is a jump table at `$80008000` in groups (SVC `$0000`, AUDIO `$0400`, CDA `$0800`, DVD
`$0C00`, DVDA `$1000`, NTC `$1200`, SVR `$1400`, VCD `$1800`, VIDEO `$1C00`). Some of the names in
`PresentationEngine.cpp` are guesses that don't fit the N501 player: `$0148` (`_API_FindDiskType`)
returns the PE's media mode (4 DVD, 5 dual layer DVD, 1 CD, 2 video CD; from the HAL disc type
through tables at `$8066DF74` and `$8066DF48`), and the player then calls `$0010`, `$0068` and
`$0288` (`_API_DVD_Mount`). The API functions post a function to the PE's worker
(`$80609C28`) and yield (`$20300ABA`, a software interrupt) until it is done.

### Drive and CDI

The PE reads the disc through the Coded Data Interface (comm bus `$4A`), which sends each sector
as 2064 bytes (ID, IED, CPR_MAI, 2048 data bytes, EDC) to the MPE the CDI configuration names
(bits 5-11; MPE 1 for the N501 PE). The first packet of a sector has `$20` in bits 16-23 of
`comminfo`.

- `DRIVESEEKPHYSICAL(dir, sector, flags, blocks)`: bit 0 of flags sends the data through the CDI,
  bit 1 stops after `blocks` ECC blocks of 16 sectors, `$1000` moves the drive and leaves the CDI
  as it is. The HAL programs the CDI with register 0 = count, register 4 = mode (`$04` counted,
  `$24` continuous), register 3 = 2 (start).
- The demultiplexer on MPE 1 (overlay `iram1dB`/`over1dB`, receive handler at `$20300412`)
  compares each sector's number (ID bits 0-23) with the one it expects (MPE 3 sends command
  `$E6`), and finishes a read when the sector after the last one arrives: a counted read gets
  that sector too. A packet with `$10` in bits 16-23 of `comminfo` aborts the sector in progress.
- `DVDDevice::Mount()` (`$805B25B6`) reads the physical format information from the control data
  zone (`$2F200`, retries at `$2F600` and `$2FA00`), then the copyright information at `$2F202`,
  and asks the CDI for the CPR_MAI of the last sector: CDI register 3 = 6, answered by a packet
  whose words 2-3 hold it (zero without CSS). Then it mounts UDF (anchor at disc sector `$30100`,
  LBA 256), looks for `/udf/NUON/nuon.run` (a NUON enhanced disc) and the `VIDEO_TS` files.
- Disc sectors: the data area starts at `$30000` (LBA 0). Nuance builds the lead-in's physical
  format information from the image size (DVD-ROM, 120 mm, one layer, data area `$30000` to the
  end of the image).

### Video

The PE programs the video display generator (`$41`) with mode 2 packets (long word 0 bit 30 set;
register in bits 24-29, data in bits 0-23; long words with bit 31 set are not register writes)
and the DMA controller (`$47`).

- VDG `vidCtrl1` (register 1): bits 0-4 main channel mode (16-19 MPEG), bit 7 main channel on, bits
  8-12 OSD mode (0 4-bit CLUT, 9 8-bit CLUT, 1 and 2 16-bit), bit 15 OSD on. Registers `$0F`/`$10`
  hold the OSD's horizontal start and end in quarter pixels, `$15`/`$16` its first and last line of
  a field; `$13`/`$14`/`$1A` the main channel's (from #124).
- VDG CLUT: mode 1 writes to registers `$200-$2FF` (Y, Cr, Cb, A); a CLUT pixel of 0, 0, 0 is
  transparent. The player's menus are an 8-bit CLUT OSD at `$4079AC00`.
- DMA controller register writes are long words with bits 30 and 31 clear: bits 28-29 the channel
  (0 main, 1 OSD, 3 a plane the PE fills with black during DVD playback), bits 24-27 the
  register, bits 0-23 the data. Register 0 is the channel's base in units of 128 bytes, register 2
  the main channel's chroma map. MPEG frames rotate through five buffers (`$40521000`-`$4071C000`,
  chroma at luma + `$54600`). During playback the PE also rewrites main channel registers 8, 9, `$A`
  and `$C` about 200 times a field, a line offset in `$A` stepping by 2 (not modelled; the whole
  frame is shown).
- The BIOS's `VidConfig` (`$8078EDB8`) builds the same register lists from `VidChannel`s, which is
  where the meanings above come from.

### Audio

The PE's audio MPE sets the audio interface's DMA control (`$43` register `$2C`) to `$23B1`: DMA
on, half and wrap interrupts, 16 KB buffer, 32-bit samples. AC-3 decodes with MPE 0's data ROM
tables (#123).

## Not done yet

- DVD subpictures: menu button highlights and subtitles are not shown.
- The IR remote; remote-only functions (title menu, setup, chapter skip) need it or the controller
  combinations the player maps them to.
- CSS: encrypted discs.
- NUON enhanced discs started from the player, video CDs, audio CDs and MP3 discs.
- The libretro core option for `[PlayerROM]`.
- Speed: single threaded, the PE runs slower than real time (see #124).
