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
   `VIDEO_TS` directory starts the player instead of a game, unless its `NUON` directory holds a
   game: a NUON enhanced movie starts the player too, and the player starts the movie's NUON
   program (see *NUON enhanced movies*). Loading the ROM file itself starts the player without a
   disc.

The player keeps its settings (menu language, parental level and password, TV type and so on) in a
file next to the ROM, `<rom>.nv`, the 256 byte EEPROM of the board. Without one it starts with the
HAL's factory defaults. Game saves in `FlashEEPROM.bin` are not touched: while the player runs,
the flash shows the ROM and the save contents stay aside.

Only discs without CSS play: decrypted copies, or discs authored without encryption.

The libretro core takes `[PlayerROM]` from the `nuance.cfg` in the system folder's `nuance/`
subfolder, next to the BIOS files. The controller drives the player there, and the movies' NUON
programs too; the remote's other keys (DISPLAY, ZOOM, the disc menu and so on) have no button.

### Controls

The player takes the NUON controller, so Nuance's controller mapping drives it:

| Button | Player |
|---|---|
| D-pad | move in menus |
| A | select |
| START | pause / play |
| NUON | the player's NUON menu (enhanced disc, applications) |

The keyboard also works the player's IR remote, while the player runs (both window frontends):

| Key | Remote |
|---|---|
| Numpad 0-9 | digits |
| Enter | ENTER |
| Backspace | RETURN |
| Space | PLAY |
| Home | TITLE MENU |
| M | DISC MENU |
| End | STOP |
| Page Up / Page Down | previous / next chapter |
| [ / ] | fast reverse / fast forward |
| U | SUBTITLE |
| L | AUDIO |
| G | ANGLE |
| I | DISPLAY |
| Z | ZOOM |
| P | SETUP |
| C | CLEAR |

The remote's arrow keys are the controller's D-pad.

### NUON enhanced movies

Four DVDs came out with NUON features: The Adventures of Buckaroo Banzai Across the 8th Dimension,
Bedazzled, Dr. Dolittle 2 and Planet of the Apes. Each holds `NUON/nuon.run` next to `VIDEO_TS`: VM
Labs' own DVD navigator (the same player code as the N501's application, with the NUON features
added), signed with a "Bles" header like a game's. Byte 6 of that header is 1 for an enhanced movie
and 0 for a game; the player reads it after mounting the disc, shows "NUON Enhanced Movie" and
calls the BIOS's `LoadGame("/udf/NUON/nuon.run")`. Nuance's `LoadGame` (`PlayerROM_LoadGame`) reads
the file from the disc image, stops the PE and the other MPEs, resets the BIOS as at boot and starts
the program, keeping the player's firmware: the program's `LoadPE` gets the ROM's PE, which mounts
the disc again. The program reads `/udf/NUON/nuon.dat` (its menus, in the format of the player's
`ui.dat`) with `FileOpen`, which Nuance serves from the disc image.

It takes the remote through the HAL entry `IRGETEXTCONTROLEVENT`, which polls `IRGETKEY` and turns
the key into one of the navigator's control events with `IRGENERATEEXTCONTROLEVENT`. Nuance runs the
ROM HAL's own code for those two (`HAL_InstallROMEntries`: the HAL's sections from `$80760940` up,
and the two entries of its jump table); what they call goes to the HAL model.

Buckaroo Banzai's NUON features, all of which work: the menus show a centred 4:3 part of the 16:9
menus (pan-scan, the player's default TV setting), the remote and the controller work them, and from
SPECIAL FEATURES, *Enhanced NUON Features* opens the program's own menu with a video window:

- **Viddies**: three short programmes cut from the film (Jet Car 5:10, Gadgets & Gizmos 2:40,
  Commentary Digest 18:00), played in the window with captions.
- **Gamma Zooms**: three sets of production drawings (Jet Car Designs, Tour Bus Schematics, Complex
  88 Schematics); each drawing is shown, then zoomed into.
- **Scene Selection**: the chapters, each previewed in the window as it is selected.
- DISPLAY shows the program's own information panel (title, chapter, time, angle, audio, subtitle).
- During the film, ZOOM shows the program's zoom control and the NUON key its NUON menu (Exit
  Enhanced Mode, Available Applications).

Dr. Dolittle 2 runs the same program with its own `nuon.dat`: MENU skips the trailers to the
menu, and SPECIAL FEATURES, *NUON Enhanced Features* has Scene Selection, Viddies (seven), Gamma
Zooms and Hyper Slides (captioned stills); all of them work.

The PE decodes these in emulated time only with the NUON's own clock: run with `--cycles-per-us 54`
(nuance-cli), or the sound has gaps.

Rips made by copying the files and writing a new image (genisoimage) play, but the image must hold
the `NUON` directory: a copy of `VIDEO_TS` alone plays as a plain DVD.

### Test discs

The Blender Foundation's Sintel DVD (Creative Commons Attribution; `Sintel_NTSC.iso` of the
`sintel-dvd` item on archive.org) is a commercially mastered disc to test with: it boots to the
licence screen and the motion menu, plays the film letterboxed, and takes the remote's keys.

Two scripts in `tools/dvd` author small NTSC test discs with ffmpeg, ImageMagick, dvdauthor,
spumux and genisoimage (`make-test-dvd.sh`, `make-menu-dvd.sh`):
a 30 s title (test pattern with a timecode, 1 kHz AC-3 tone, chapters at 0:10 and 0:20), and a
disc with a two-button menu (framed by its subpicture highlight) leading to two titles with
subtitles. They play from boot to end, with picture, sound and subpictures; the menu is driven
with DOWN and A or the remote's ENTER, and TITLE MENU returns to it.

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
| `IRGETEXTCONTROLEVENT`, `IRGENERATEEXTCONTROLEVENT` | the ROM HAL's own code (*NUON enhanced movies*) |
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

### IR remote

The HAL decodes the remote's signal into a key number from 0 to 79. `IRSETMODE`/`IRGETMODE` keep
a mode (the PE uses 1, the BIOS 3; both get the same key numbers), `IRGETSTATUS` returns 1 when a
key is waiting, `IRGETKEY(buf)` stores 2 bytes (flags, key number) and returns 0, or -1. The PE
polls it, logs `IR_Mgr: IR Key = %02x %02x` and hands the player application a control event; the
application does not read the remote or the controller array itself (the PE reads controller 1
for the NUON controller). The BIOS polls the remote too, for programs: it turns flag bit 7 into a
release and the key number into `remote_buttons` (`IR_*` bits of the SDK's `joystick.h`) and
controller buttons of controller 0, from two tables in the boot block.

Key numbers: 0-9 digits, 11-12 POWER, 13-14 OPEN/CLOSE, 15 STOP, 16 PLAY (START), 17/18
previous/next chapter, 19/20 fast forward/reverse, 21/22 slow forward/reverse, 23 RESUME, 24
DISPLAY, 25-28 up, down, left, right, 29 ENTER (A), 30 CLEAR, 31 RETURN (B), 32 SETUP, 33 TITLE
MENU, 34 DISC MENU, 35 ANGLE, 36 SUBTITLE, 37 AUDIO, 45 ZOOM, 47 NUON, 49 VOLUME.

Nuance's model queues one key number for each key press (`RemoteKey`, called by the window
frontends) and returns flags 0.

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
  While it waits for the first sector of a continuous read, the PE gives the same command again
  about every 100 µs; the drive goes on reading (starting over each time, no sector would ever
  arrive and the PE gives up with `VOBS_Mgr::TooManyRetries() read error`).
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
  (0 main, 1 OSD, 2 subpicture, 3 subpicture highlight), bits 24-27 the register, bits 0-23 the
  data. Register 0 is the channel's base in units of 128 bytes, register 2
  the main channel's chroma map. MPEG frames rotate through five buffers (`$40521000`-`$4071C000`,
  chroma at luma + `$54600`, given in register 2). Register `$D` is the vertical step: lines of the
  frame fetched for each line shown, in units of 1/`$4000` (bit 0 a flag; `$4001` for a 4:3
  picture). A 16:9 picture on a 4:3 display is letterboxed: VDG `$13`/`$14` give a window of 180
  lines a field from line `$35`, register `$D` is `$5555`, and the PE moves the fetch on line by
  line (registers 8, 9, `$A` source line, `$C` interpolation phase). Nuance scales the frame into
  the window as a whole, with black above and below.
- Pan-scan (a 16:9 picture filling a 4:3 display) and zoom show part of the frame's width: main
  channel register 8 bits 0-9 give the frame's line length in 16 byte units (45: 720 pixels), register
  `$B` bits 0-13 the pixels fetched from each line in pairs and bits 14-17 the column the fetch
  starts at in units of 8, and VDG `$02` scales them across the display (frame columns for each
  column shown, in 1/`$800`; `$600` for pan-scan) from the column VDG `$0D` gives (`$21F`, quarter
  pixels, is the display's first column). A centred pan-scan of a 720 pixel frame fetches 560 pixels
  from column 80.
- The BIOS's `VidConfig` (`$8078EDB8`) builds the same register lists from `VidChannel`s, which is
  where the meanings above come from.
- The PE keeps a list of register writes sorted by video line and sends each at its line, moving
  the vertical interrupt line (`$12C`) on in every interrupt.

The PE builds several of these register writes with `or #n,<>#m,Sk` after an immediate extension
of 0, which llama writes for `n` from 16 to 31 (`or #25,<>#7,r3` is `8800 0000 9b23 b547`, giving
`$32000000`). Nuance took `n` as signed there, so those writes came out as `$F3FFFFFF`-style long
words with bit 31 set; it now takes the extension, as for the other immediate forms.

### Subpictures

The VDG decodes DVD subpictures (subtitles, menu buttons) itself, from the run-length coded pixel
data (2 bits a pixel, as in a DVD subpicture unit) in the PE's SP track buffers (`$D000` each,
from `$4018C200`). In every field the PE writes, at the subpicture's first line:

| Register | Meaning |
|---|---|
| VDG 4 bit 18 | subpicture on (written at the start of every field) |
| VDG `$2F`, `$30` | first x, and the last x's start + 1, in quarter pixels like the main channel's (`$0D`) |
| VDG `$31`, `$32` | first line of the field, line after the last |
| VDG `$36` | colours of pixel values 3, 2, 1, 0 (4 bits each), CLUT entries `$F0`-`$FF` |
| VDG `$37` | their contrasts, 0 transparent to 15 opaque |
| DMA channel 2 register 0, register `$B` bits 14-17, VDG `$2E` bits 4-7 | address of the field's first line of data: bits 8-31, 4-7, 0-3 |
| VDG `$34`, `$35`, `$33` | highlight band: first line, line after the last, long words of highlight data (2 per entry); `$107` with no band |
| DMA channel 3 register 0, register `$B` bits 14-17, VDG `$2E` bits 9-12 | address of the highlight entries |

The program chain's 16 colours go to CLUT entries `$F0`-`$FF`. A highlight entry (16 bits each:
first x, colours, contrasts as in VDG `$36` and `$37`, x after the last) gives a selected or
activated button its colours inside the band; the PE keeps it in the last 16 bytes of an SP track buffer and sends the band's
registers at the band's first line. Nuance keeps the registers of each field as they arrive, and
draws a field's subpicture once the PE starts the next field of the same parity.

### Audio

The PE's audio MPE sets the audio interface's DMA control (`$43` register `$2C`) to `$23B1`: DMA
on, half and wrap interrupts, 16 KB buffer, 32-bit samples. AC-3 decodes with MPE 0's data ROM
tables (#123).

## Not done yet

- The remote's keys repeat on a real remote while held; Nuance sends one key number for each press.
- Subpicture details not seen on the test discs: wide-screen (letterbox, pan-scan) subpictures,
  more than one highlight band, a highlight starting below the subpicture's first line.
- CSS: encrypted discs.
- Video CDs, audio CDs and MP3 discs.
- The NUON features of Bedazzled and Planet of the Apes (no images of them tried yet).
- Zooming in during the film: the zoom control shows, but one press of UP does not zoom (a real
  remote repeats a key while it is held; the model sends one key number for each press).
- A libretro core option for `[PlayerROM]` (nuance.cfg only), and the remote's keys in libretro.
- Speed: single threaded, the PE runs slower than real time (see #124).
