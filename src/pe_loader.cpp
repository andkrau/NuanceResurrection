#include "basetypes.h"
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstdarg>
#include <cctype>
#include <cstring>
#include <string>
#include <vector>
#include "pe_loader.h"
#include "archive.h"
#include "Bios.h"
#include "byteswap.h"
#include "comm.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "player_rom.h"
#include "hal_n501.h"

// Disc images can be larger than 2 GB
#if defined(_MSC_VER)
#define DISC_FOPEN fopen
#define DISC_FSEEK(f, off, w) _fseeki64(f, (__int64)(off), w)
#elif defined(__i386__) || defined(_M_IX86)
#define DISC_FOPEN fopen64
#define DISC_FSEEK(f, off, w) fseeko64(f, (off64_t)(off), w)
#else
#define DISC_FOPEN fopen
#define DISC_FSEEK(f, off, w) fseeko(f, (off_t)(off), w)
#endif
#include "PresentationEngine.h"
#include "audio.h"
#include "timer.h"
#include "video.h"

extern uint32 vdgCLUT[];

extern NuonEnvironment nuonEnv;
extern std::string g_ISOPath; // disc image (2048 byte sectors) the program was loaded from

namespace {

bool bLoaded = false;

// NUANCE_DRIVELOG=1 logs the HAL calls made without the PE and the CD drive activity to drivelog.txt
bool DriveLogOn()
{
  static const bool bOn = (getenv("NUANCE_DRIVELOG") != nullptr);
  return bOn;
}
void DriveLog(const char* const fmt, ...)
{
  if(!DriveLogOn())
    return;
  if(FILE* const f = fopen("drivelog.txt", "a"))
  {
    va_list args;
    va_start(args, fmt);
    vfprintf(f, fmt, args);
    va_end(args);
    fclose(f);
  }
}

// System RAM the PE image writes outside of its own memory (0x804E0000 up): the PE API jump table
// and the HAL jump table
constexpr uint32 PE_TABLE_START = DVD_JUMPTABLE_START;
constexpr uint32 PE_TABLE_SIZE = 0x2400U;
constexpr uint32 HAL_TABLE_SIZE = HAL_ENTRIES << 3;
uint8 savedPETable[PE_TABLE_SIZE];
uint8 savedHALTable[HAL_TABLE_SIZE];

// MPE3 local memory the PE start-up code replaces (its data, interrupt code and stack)
constexpr uint32 MPE3_IRAM_START = MPE_IRAM_BASE;
constexpr uint32 MPE3_IRAM_SIZE = 0x1000U;
constexpr uint32 MPE3_DTRAM_START = MPE_DTRAM_BASE + 0x800U;
constexpr uint32 MPE3_DTRAM_SIZE = 0x800U;
uint8 savedIRAM[MPE3_IRAM_SIZE];
uint8 savedDTRAM[MPE3_DTRAM_SIZE];

// MPE3 interrupt setup the PE start-up code replaces
struct SavedMPE3
{
  uint32 intvec1, intvec2, intctl, inten1, inten2sel, sp;
} savedMPE3;

// PE time (usec): the clock behind the PE's timers, its video line counter, the audio output
// and the drive. The PE expects its decoders to keep pace with these clocks and stalls when
// they do not, so PE time follows emulated progress: each PE_Pump call is one packet on every
// MPE, and PE time never runs ahead of host time. When the emulation is slower than the
// hardware, the presentation plays slower, in step with its decoding.
// The emulated decoders need more packets per second of video than the 54 MHz hardware has
// cycles: a DVD clip deadlocks at 12 million packets per PE second and plays at 18 million.
constexpr uint64 MPE_PACKETS_PER_SECOND = 20000000;
constexpr uint32 PE_TIME_STEP_CALLS = 64; // PE_Pump calls per PE time update
uint64 peTime;
uint64 peHostTime;     // host time (usec) of the last PE time update
uint64 pePacketUnits;  // packets * 1000000 not yet counted in peTime
uint32 pumpCalls;

uint64 PETime()
{
  return peTime;
}

void ResetPETime()
{
  peTime = 0;
  peHostTime = useconds_since_start();
  pePacketUnits = 0;
  pumpCalls = 0;
}

void AdvancePETime()
{
  const uint64 host = useconds_since_start();
  const uint64 hostElapsed = host - peHostTime;
  peHostTime = host;
  pePacketUnits += (uint64)PE_TIME_STEP_CALLS * 1000000;
  uint64 emulated = pePacketUnits / MPE_PACKETS_PER_SECOND;
  pePacketUnits %= MPE_PACKETS_PER_SECOND;
  if(emulated > hostElapsed)
  {
    emulated = hostElapsed;
    pePacketUnits = 0;
  }
  peTime += emulated;
}

// System timers as programmed by the PE over the miscellaneous IO interface. The timers count
// the 54 MHz system clock divided by (timerPre + 1).
constexpr uint64 SYSTEM_CLOCKS_PER_USEC = 54;
uint32 timerPre;
int32 savedTimerRate[2];
struct SystemTimer
{
  bool bRunning;
  uint64 clocks;  // system clocks per interrupt
  uint64 start;   // PE time at which the timer was started
  uint64 due;     // interrupts due by the last PE time update
  uint64 raised;  // interrupts raised since the timer was started
} timer[2];
constexpr uint32 timerInterrupt[2] = { INT_SYSTIMER0, INT_SYSTIMER1 };

// HAL table the PE hands over with HAL $6148; its third word points to the PE's clock
uint32 halTable;

// Audio output interface ($43), driven by the PE's audio code: a circular DMA buffer in
// main bus DRAM, with interrupts when the fetch pointer passes the middle and wraps. The
// buffer is played at 48 kHz (the PE's rate); the main left and right channels go to the
// host as 16-bit stereo.
constexpr uint32 AUDIO_SS_CTRL = 0x00;
constexpr uint32 AUDIO_SS_LEFT_ALIGN = 1U << 28;
constexpr uint32 AUDIO_DMA_BASE = 0x28;
constexpr uint32 AUDIO_DMA_CTRL = 0x2C;
constexpr uint32 AUDIO_DMA_POINTER = 0x30;
constexpr uint32 AUDIO_RATE = 48000;
uint32 audioDMABase;
uint32 audioDMACtrl;
bool bAudio;            // DMA enabled with the half and wrap interrupts
uint32 audioFrameBytes; // bytes per sample in the DMA buffer
uint32 audioRightOffset;
uint32 audioSSCtrl;      // synchronous serial control: data alignment of 32-bit samples
uint32 audioHalfFrames; // samples per half buffer
uint64 audioStart;      // PE time at which DMA was enabled
uint64 audioDue;        // half buffers played by the last PE time update
uint64 audioRaised;     // half buffer interrupts raised since DMA was enabled
uint8* audioPeriod;     // one half buffer as 16-bit stereo

// Video display generator ($41) vertical interrupt line (vidVint). The PE moves it on in each
// video interrupt to get several interrupts per field. The line counter runs from PE time
// at the NTSC line rate, 1 to 525.
constexpr uint32 VDG_VID_VINT = 0x12C;
constexpr uint32 VIDEO_LINES = 525;
constexpr uint64 VIDEO_LINES_PER_SECOND_X1000 = 525ull * 29970ull; // lines per 1000 seconds
uint32 vidVint;
uint64 videoStart;     // PE time of line count 0
uint64 videoLine;      // lines counted by the last PE time update
uint64 videoLastLine;  // last line checked against vidVint
constexpr uint64 VIDEO_LATE_LINES = 64;
bool bVidVintNew;      // vidVint written since the last video interrupt

// Main video channel. The PE sets up the VDG with mode 2 register writes (long word 0 bit 30 set,
// register in bits 24-29, data in bits 0-23 of each long word): vidCtrl1 (main display enable,
// display mode), pixPlen (4 x pixels per line), pixVstart/pixVend (lines per field). It gives
// the frame buffer address to the DMA controller in a way the hardware documentation does not
// describe, so the frame shown is read from the PE's display state instead: the address of the
// luma map at PE_DISPLAY_FRAME, in the PE image whose code reads it from there (checked at
// PE_DISPLAY_FRAME_CODE). The chroma map follows the luma map.
// With another PE image (the DVD-N501's PE 1.3.51), the frame is the one the DMA controller
// fetches: its register 0 for the main channel (DMAC_BASE below).
constexpr uint32 VDG_MODE2 = 0x40000000;
constexpr uint32 VDG2_CTRL1 = 0x01;
constexpr uint32 VDG2_PIX_VSTART = 0x13;
constexpr uint32 VDG2_PIX_VEND = 0x14;
constexpr uint32 VDG2_PIX_PLEN = 0x1A;
constexpr uint32 VDG_PIX_VSTART = 0x0AC;
constexpr uint32 VDG_PIX_VEND = 0x0B0;
constexpr uint32 VDG_PIX_PLEN = 0x104;
constexpr uint32 VDG_CTRL1_MAIN_ENABLE = 0x80;
constexpr uint32 VDG_MODE_MPEG_PROGRESSIVE = 16; // modes 16, 17: progressive source
constexpr uint32 VDG_MODE_MPEG_INTERLACED = 18;  // modes 18, 19: interlaced source
constexpr uint32 PE_DISPLAY_FRAME = 0x8060B244;
constexpr uint32 PE_DISPLAY_FRAME_CODE = 0x805AB2EA;
constexpr uint8 PE_DISPLAY_FRAME_CODE_BYTES[8] = { 0x8C, 0x03, 0x05, 0x92, 0xDD, 0x64, 0x9B, 0xAA }; // mv_s #PE_DISPLAY_FRAME,r11
uint32 vdgCtrl1;
uint32 vdgPixVstart;
uint32 vdgPixVend;
uint32 vdgPixPlen;

// On-screen display (OSD) channel, which a DVD player's menus use. vidCtrl1 bit 15 enables it,
// bits 8-12 hold its display mode (0: 4-bit CLUT, 9: 8-bit CLUT, 1 and 2: 16-bit), as the BIOS's
// VidConfig sets them. Its horizontal start and end (in quarter pixels) and vertical start and
// end (lines per field) are VDG registers too.
constexpr uint32 VDG2_OSD_HSTART = 0x0F;
constexpr uint32 VDG2_OSD_HEND = 0x10;
constexpr uint32 VDG2_OSD_VSTART = 0x15;
constexpr uint32 VDG2_OSD_VEND = 0x16;
constexpr uint32 VDG_CTRL1_OSD_ENABLE = 0x8000;
constexpr uint32 VDG_OSD_MODE_4BIT = 0;
constexpr uint32 VDG_OSD_MODE_8BIT = 9;
uint32 vdgOsdHstart;
uint32 vdgOsdHend;
uint32 vdgOsdVstart;
uint32 vdgOsdVend;

// The DMA controller ($47) fetches the display channels' pixels. Long words with bits 30 and 31
// clear write its registers: bits 28-29 select the channel (0 main, 1 OSD, 2 the DVD
// subpicture, 3 its highlight), bits 24-27 the register, bits 0-23 the data. Register 0 is the
// channel's base address in units of 128 bytes; register 2 is the main channel's second base
// (the chroma map of an MPEG frame).
constexpr uint32 DMAC_MAIN = 0;
constexpr uint32 DMAC_OSD = 1;
constexpr uint32 DMAC_SP = 2;
constexpr uint32 DMAC_HIGHLIGHT = 3;
constexpr uint32 DMAC_BASE = 0;
constexpr uint32 DMAC_BASE2 = 2;
constexpr uint32 DMAC_OFFSET = 0xB;
// Main channel register $D: lines of the frame fetched for each line shown, in units of 1/$4000
// (bit 0 is a flag). A 16:9 picture letterboxed on a 4:3 display shows a 480 line frame in 360
// lines ($5555), which the PE gets by moving the fetch on line by line (registers 8, 9, $A, $C)
// in a window of 180 lines a field (VDG $13-$14).
constexpr uint32 DMAC_STEP = 0xD;
constexpr uint32 DMAC_STEP_ONE = 0x4000;
// Main channel register 8 bits 0-9: the frame's line length in units of 16 bytes (45, 720 pixels).
// Register $B: bits 0-13 the pixels fetched from each line in pairs, bits 14-17 the column the
// fetch starts at in units of 8 (pan-scan and zoom show part of the frame's width; the VDG's
// $02 scales it across the display: frame columns for each column shown, in 1/$800).
constexpr uint32 DMAC_LINE = 8;
constexpr uint32 DMAC_FETCH = 0xB;
constexpr uint32 VDG2_MAIN_HSTEP = 0x02;
// First line of a field the full display shows
constexpr uint32 VDG_FIRST_LINE = 0x17;
// The full display's first column, in quarter pixels, as the main channel's (VDG $0D), OSD's and
// subpicture's are given
constexpr uint32 VDG_FIRST_COLUMN = 0x21F;
uint32 dmacMainBase;
uint32 dmacMainBase2;
uint32 dmacMainStep;
uint32 dmacMainLine;
uint32 dmacMainFetch;
uint32 dmacOsdBase;
uint32 dmacSpBase;
uint32 dmacHighlightBase;

// DVD subpicture (SP). The VDG decodes a subpicture's run-length coded pixels itself (DVD
// subpicture format, 2 bits a pixel), fetched by DMA channel 2 from the PE's SP track buffer.
// In each field the PE sets the field's first line of data and the display area; the address is
// split over DMA channel 2's base (bits 8-31), its register $B bits 14-17 (address bits 4-7) and
// VDG register $2E bits 4-7 (address bits 0-3). The SP's colours and contrasts select from CLUT
// entries $F0-$FF (the program chain's palette) and their opacity. A menu button's highlight is
// a band of lines (VDG $34-$35) in which a highlight entry from DMA channel 3 (address bits 4-7 in
// its register $B, bits 0-3 in VDG $2E bits 9-12) gives other colours and contrasts from one x
// to another: first x, colours, contrasts, x after the last, 16 bits each. VDG $33 counts its long
// words. The PE writes the band's registers at the band's first line, so each field's bands are
// kept as they arrive, and a field is shown once the PE starts the next field of its parity.
// Vertical ends are the line after the last; the horizontal end is 1 quarter pixel after the
// last pixel's start.
constexpr uint32 VDG2_SP_CTRL = 0x04;       // bit 18: subpicture on
constexpr uint32 VDG_SP_ENABLE = 0x40000;
constexpr uint32 VDG2_MAIN_HSTART = 0x0D;
constexpr uint32 VDG2_SP_ADDRESS = 0x2E;
constexpr uint32 VDG2_SP_HSTART = 0x2F;     // quarter pixels, as the main channel's
constexpr uint32 VDG2_SP_HEND = 0x30;
constexpr uint32 VDG2_SP_VSTART = 0x31;     // lines of a field
constexpr uint32 VDG2_SP_VEND = 0x32;      // line after the last
constexpr uint32 VDG2_HL_LONGS = 0x33;
constexpr uint32 VDG2_HL_VSTART = 0x34;
constexpr uint32 VDG2_HL_VEND = 0x35;      // line after the last
constexpr uint32 VDG2_SP_COLOR = 0x36;      // colour of pixel values 3, 2, 1, 0 (4 bits each)
constexpr uint32 VDG2_SP_CONTRAST = 0x37;   // their contrast, 0 transparent to 15 opaque
constexpr uint32 SP_CLUT_FIRST = 0xF0;
constexpr uint32 SP_BUFFER_SIZE = 0xD000;   // the PE's SP track buffers (the largest SP unit fits)
constexpr uint32 SP_WIDTH = 720;
constexpr uint32 SP_HEIGHT = 480;
uint32 vdgRegs2[64];   // mode 2 registers as written
struct SpHighlight
{
  uint32 vstart, vend;
  uint32 entries;
  uint16 entry[4][4]; // first x, colours, contrasts (as VDG $36 and $37), x after the last
};
constexpr uint32 HL_FIRST_X = 0;
constexpr uint32 HL_COLOR = 1;
constexpr uint32 HL_CONTRAST = 2;
constexpr uint32 HL_END_X = 3;
struct SpField
{
  bool bValid;
  uint32 address;      // first line's data
  uint32 hstart, hend, vstart, vend;
  uint32 color, contrast;
  std::vector<SpHighlight> highlights;
} spField[2],          // top and bottom field as the PE sets them up
  spShown[2];          // the last complete ones
// The PE sets up the SP DMA for every field it shows a subpicture in: a field it has stopped
// setting up (a menu's buttons once the film plays) shows none. Counted in PE fields, as display
// refreshes on host time can come more often than the PE's fields.
constexpr uint32 SP_STALE_FIELDS = 4;
uint32 spFieldsSinceSetup[2];
std::vector<uint32> spPixels[2]; // composed OSD and SP, shown alternately
uint32 spPixelsShown;
bool bDisplayFrameKnown; // the PE image is the one PE_DISPLAY_FRAME belongs to
bool bDisplayTaken;      // the PE has enabled the main display: it drives the display from then on
uint64 displayField;     // field of the last display update

// Nuance audio state while the PE is loaded
struct SavedAudio
{
  uint32 rate, bufferSize, channelMode, oldChannelMode;
  uint8* buffer;
} savedAudio;

// Coded Data Interface. Commands from an MPE carry a code in the transmit status (comminfo):
// $80 query the configuration, $90 write the configuration (long word 0), $A0 write register
// (long word 0 bit 31 set, register in bits 0-15, value in long word 1).
constexpr uint32 COMM_ID_CDI = 0x4A;
constexpr uint32 CDI_QUERY = 0x80;
constexpr uint32 CDI_CONFIG = 0x90;
constexpr uint32 CDI_REGISTER = 0xA0;
constexpr uint32 CDI_COMMAND = 3;               // register
constexpr uint32 CDI_COMMAND_READ_CPR_MAI = 6;  // command
constexpr uint32 CDI_STATUS_TOP_BYTE = 0x20; // first long word of a sector
uint32 cdiConfig;
uint32 cdiRegister[16];

uint32 CDIDestination()
{
  return (cdiConfig >> 5) & 0x7FU;
}

// Audio input channel 2 (audio interface registers $204 and $208) as the interface to a CD drive:
// ain2Data bits 16-22 name the MPE the data goes to; with cdiEnable (ain2Special bit 2) it reaches
// that MPE through the CDI, so it arrives from the CDI's comm bus ID
constexpr uint32 AIN2_DATA = 0x204;
constexpr uint32 AIN2_SPECIAL = 0x208;
constexpr uint32 AIN2_CDI_ENABLE = 4;
uint32 ain2Data;
uint32 ain2Special;

// Drive: reads 2048 byte sectors of the disc file into the CDI as DVD data sectors of 2064
// bytes: ID (sector information byte, 24 bit sector number), IED (2), CPR_MAI (6), the 2048
// data bytes, EDC (4). The receiver checks the sector numbers against the ones it was asked to
// present, which count from the sector GET_PHYSICAL returned.
constexpr uint32 SECTOR_SIZE = 2048;
constexpr uint32 SECTOR_HEADER_SIZE = 12;
constexpr uint32 RAW_SECTOR_SIZE = SECTOR_HEADER_SIZE + SECTOR_SIZE + 4;
constexpr uint64 DRIVE_BYTES_PER_SECOND = 2 * 1385000; // twice DVD speed
std::string discFile;
uint32 discFirstSector = PE_DISC_FILE_SECTOR; // disc sector of the file's first sector
uint32 discSectors;   // sectors in the file, for the physical format information
bool bDiscImage;      // the file is a whole disc: the lead-in has the control data zone
FILE* disc;
bool bReading;
uint32 readSector;     // sector being sent
uint32 readFirst;      // sector the read started at
uint32 readOffset;     // bytes of it already sent
uint64 readStart;      // PE time at which reading started
// CD drive (HAL $6320, used without the PE by programs that decode CD data on an MPE themselves):
// the drive plays from an absolute sector address (sector number + 150) and its decoder sends the
// raw 2352 byte sectors as they come off the disc - sync, header (address in BCD minutes, seconds,
// frames; mode 1), the 2048 data bytes from the disc image, EDC, ECC - scrambled as on the disc and
// in the byte order of 16-bit audio samples (each pair of bytes swapped), through audio input
// channel 2. The program finds the sync and the headers in the stream.
constexpr uint32 CD_RAW_SECTOR_SIZE = 2352;
constexpr uint32 CD_ADDRESS_OFFSET = 150;          // address of sector 0
// The stream is paced by the packets the receiving MPE executes, so that its program sees the data
// rate of a real drive however fast the emulation runs: one 16 byte packet per CD_PACKET_CLOCKS
constexpr uint64 CD_SPEED = 2;                     // 2x CD speed
constexpr uint64 CD_PACKET_CLOCKS = 54000000 / (CD_SPEED * 75 * CD_RAW_SECTOR_SIZE / 16);
constexpr uint64 CD_SEEK_CLOCKS = 54000000 / 30;   // from the play command to the first data
uint64 cdClock;        // packets the target MPE has executed while the drive plays
uint64 cdNextClock;    // cdClock at which the next packet is due
bool bCD;              // reading is from the CD drive
bool bCDPump;          // the CD drive turned the PE pump on
FILE* cdImage;         // the disc image (2048 byte sectors) the CD data comes from
uint8 sector[CD_RAW_SECTOR_SIZE];
uint64 readDue;        // packets due by the last PE time update
uint64 readSent;       // packets sent since reading started
uint32 readRemaining;  // sectors the CDI still takes, or 0 for no limit
bool bReadLimited;     // the CDI stops after a number of sectors

void StopReading()
{
  bReading = false;
  bCD = false;
}

// ECMA-130 scrambler sequence for bytes 12-2351 of a sector, and the EDC table
uint8 cdScramble[CD_RAW_SECTOR_SIZE - 12];
uint32 cdEDCTable[256];

void InitCDTables()
{
  static bool bInit = false;
  if(bInit)
    return;
  bInit = true;
  uint32 lfsr = 1;
  for(uint32 i = 0; i < sizeof(cdScramble); i++)
  {
    uint8 b = 0;
    for(uint32 bit = 0; bit < 8; bit++)
    {
      b |= (uint8)((lfsr & 1U) << bit);
      const uint32 feedback = (lfsr ^ (lfsr >> 1)) & 1U;
      lfsr = (lfsr >> 1) | (feedback << 14);
    }
    cdScramble[i] = b;
  }
  for(uint32 i = 0; i < 256; i++)
  {
    uint32 edc = i;
    for(uint32 bit = 0; bit < 8; bit++)
      edc = (edc >> 1) ^ ((edc & 1U) ? 0xD8018001U : 0U);
    cdEDCTable[i] = edc;
  }
}

uint8 ToBCD(const uint32 v)
{
  return (uint8)(((v / 10) << 4) | (v % 10));
}

// Started from a folder, the disc is that folder (the one above it, if the program is in NUON):
// an image of it is made the first time the drive plays
FILE* OpenFolderImage()
{
  static std::string imageFolder, image;
  std::string folder = nuonEnv.GetDVDBase();
  while(folder.size() > 1 && (folder.back() == '/' || folder.back() == '\\'))
    folder.pop_back();
  const size_t sep = folder.find_last_of("/\\");
  std::string last = (sep == std::string::npos) ? folder : folder.substr(sep + 1);
  for(char& c : last)
    c = (char)toupper((unsigned char)c);
  if(last == "NUON" && sep != std::string::npos && sep > 0)
    folder.resize(sep);
  if(folder != imageFolder)
  {
    imageFolder = folder;
    image = BuildIsoFromFolder(folder);
    DriveLog("CD image of the folder %s: %s\n", folder.c_str(), image.empty() ? "failed" : image.c_str());
  }
  return image.empty() ? nullptr : fopen(image.c_str(), "rb");
}

void StartReadingCD(const uint32 address)
{
  InitCDTables();
  if(!cdImage)
    cdImage = g_ISOPath.empty() ? OpenFolderImage() : fopen(g_ISOPath.c_str(), "rb");
  //PE time runs while the drive does (the PE, if loaded, keeps it running anyway)
  if(!nuonEnv.bPEPump)
  {
    ResetPETime();
    nuonEnv.bPEPump = true;
    bCDPump = true;
  }
  bCD = true;
  bReading = (cdImage != nullptr);
  DriveLog("CD play from address %u (sector %d)%s, to MPE%u from $%02X\n", address, (int)address - (int)CD_ADDRESS_OFFSET,
           bReading ? "" : " - no disc image", (ain2Data >> 16) & 0x7FU, (ain2Special & AIN2_CDI_ENABLE) ? COMM_ID_CDI : COMM_ID_AUDIO);
  readSector = address;
  readOffset = 0;
  cdNextClock = cdClock + CD_SEEK_CLOCKS;
  readDue = 0;
  readSent = 0;
}

// the next raw CD sector into 'sector'; false past the end of the disc image
bool ReadCDSector()
{
  uint8 raw[CD_RAW_SECTOR_SIZE];
  memset(raw, 0, sizeof(raw));
  memset(&raw[1], 0xFF, 10);
  raw[12] = ToBCD(readSector / (75 * 60));
  raw[13] = ToBCD((readSector / 75) % 60);
  raw[14] = ToBCD(readSector % 75);
  raw[15] = 1;
  if(readSector >= CD_ADDRESS_OFFSET)
  {
    if(fseek(cdImage, (long)(readSector - CD_ADDRESS_OFFSET) * (long)SECTOR_SIZE, SEEK_SET) != 0)
      return false;
    if(fread(&raw[16], 1, SECTOR_SIZE, cdImage) != SECTOR_SIZE)
      return false;
  }
  uint32 edc = 0;
  for(uint32 i = 0; i < 16 + SECTOR_SIZE; i++)
    edc = (edc >> 8) ^ cdEDCTable[(edc ^ raw[i]) & 0xFFU];
  for(uint32 i = 0; i < 4; i++)
    raw[16 + SECTOR_SIZE + i] = (uint8)(edc >> (i * 8));
  for(uint32 i = 12; i < CD_RAW_SECTOR_SIZE; i++)
    raw[i] ^= cdScramble[i - 12];
  for(uint32 i = 0; i < CD_RAW_SECTOR_SIZE; i += 2)
  {
    sector[i] = raw[i + 1];
    sector[i + 1] = raw[i];
  }
  return true;
}

void StartReading(const uint32 lba, const uint32 sectors = 0)
{
  if(!disc && !discFile.empty())
    disc = DISC_FOPEN(discFile.c_str(), "rb");
  bReading = (disc != nullptr);
  bReadLimited = (sectors != 0);
  readRemaining = sectors;
  readSector = lba;
  readFirst = lba;
  readOffset = 0;
  readStart = PETime();
  readDue = 0;
  readSent = 0;
}

// DVD lead-in: the control data zone, 192 ECC blocks of 16 sectors from sector $2F200. The first
// sector of each block holds the physical format information (ECMA-267): DVD-ROM version 1,
// 120 mm, one embossed layer, and the data area from $30000 to the end of the disc image.
constexpr uint32 CONTROL_DATA_ZONE = 0x2F200;
constexpr uint32 CONTROL_DATA_ZONE_SECTORS = 192 * 16;
constexpr uint32 DVD_DATA_AREA = 0x30000;
constexpr uint8 SECTOR_ID_LEAD_IN = 0x04; // zone type in the sector information byte

void PutPhysicalFormat(uint8* const p)
{
  memset(p, 0, SECTOR_SIZE);
  p[0] = 0x01; // book type DVD-ROM, part version 1
  p[1] = 0x02; // 120 mm, maximum rate 10.08 Mbit/s
  p[2] = 0x01; // one layer, parallel track path, embossed
  const uint32 end = DVD_DATA_AREA + (discSectors ? discSectors - 1 : 0);
  p[5] = (uint8)(DVD_DATA_AREA >> 16);
  p[9] = (uint8)(end >> 16);
  p[10] = (uint8)(end >> 8);
  p[11] = (uint8)end;
}

bool ReadSector()
{
  uint8 sectorInfo = 0;
  if(readSector < discFirstSector)
  {
    //before the file: no MPEG data, or a disc image's lead-in
    memset(&sector[SECTOR_HEADER_SIZE], 0, SECTOR_SIZE);
    if(bDiscImage && (readSector < DVD_DATA_AREA))
    {
      sectorInfo = SECTOR_ID_LEAD_IN;
      if((readSector >= CONTROL_DATA_ZONE) && (readSector < CONTROL_DATA_ZONE + CONTROL_DATA_ZONE_SECTORS) && !((readSector - CONTROL_DATA_ZONE) & 15))
        PutPhysicalFormat(&sector[SECTOR_HEADER_SIZE]);
    }
  }
  else
  {
    if(DISC_FSEEK(disc, (uint64)(readSector - discFirstSector) * SECTOR_SIZE, SEEK_SET) != 0)
      return false;
    if(fread(&sector[SECTOR_HEADER_SIZE], 1, SECTOR_SIZE, disc) != SECTOR_SIZE)
      return false;
  }
  const uint32 id = readSector & 0xFFFFFFU;
  memset(sector, 0, SECTOR_HEADER_SIZE);
  sector[0] = sectorInfo;
  sector[1] = (uint8)(id >> 16);
  sector[2] = (uint8)(id >> 8);
  sector[3] = (uint8)id;
  memset(&sector[SECTOR_HEADER_SIZE + SECTOR_SIZE], 0, 4);
  return true;
}

// one packet of disc data to the CDI destination MPE when its receive buffer is free
void PumpDisc(const bool bRefresh)
{
  if(bRefresh)
  {
    if(!bCD)
      readDue = ((PETime() - readStart) * DRIVE_BYTES_PER_SECOND) / (1000000 * 16) * RAW_SECTOR_SIZE / SECTOR_SIZE;
  }

  if(bCD)
  {
    const uint32 cdTarget = (ain2Data >> 16) & 0x7FU;
    if(cdTarget > 3)
      return;
    MPE& dst = nuonEnv.mpe[cdTarget];
    //PE_Pump runs after each turn of the MPEs: the packets of the target's last turn
    cdClock += dst.cycleCounter;
    if(cdClock < cdNextClock)
      return;
    if(dst.commctl & (COMM_DISABLED_BITS | COMM_RECV_BUFFER_FULL_BIT))
      return;
    if(readOffset == 0 && !ReadCDSector())
    {
      StopReading();
      return;
    }
    const uint8* const p = &sector[readOffset];
    for(uint32 i = 0; i < 4; i++)
      dst.commrecv[i] = ((uint32)p[i * 4] << 24) | ((uint32)p[i * 4 + 1] << 16) | ((uint32)p[i * 4 + 2] << 8) | (uint32)p[i * 4 + 3];
    dst.comminfo &= 0xFFU;
    dst.commctl &= ~(COMM_SOURCE_ID_BITS);
    dst.commctl |= (COMM_RECV_BUFFER_FULL_BIT | (((ain2Special & AIN2_CDI_ENABLE) ? COMM_ID_CDI : COMM_ID_AUDIO) << 16));
    dst.TriggerInterrupt(INT_COMMRECV);
    cdNextClock += CD_PACKET_CLOCKS;
    if(cdNextClock + 64 * CD_PACKET_CLOCKS < cdClock)
      cdNextClock = cdClock; // no burst after a stall
    readSent++;
    readOffset += 16;
    if(readOffset == CD_RAW_SECTOR_SIZE)
    {
      readOffset = 0;
      readSector++;
    }
    return;
  }

  if(readSent >= readDue)
    return;
  const uint32 target = CDIDestination();
  if(target > 3)
    return;
  MPE& mpe = nuonEnv.mpe[target];
  if(mpe.commctl & (COMM_DISABLED_BITS | COMM_RECV_BUFFER_FULL_BIT))
    return;

  if(readOffset == 0 && !ReadSector())
  {
    //end of the disc file
    StopReading();
    return;
  }

  const uint8* const p = &sector[readOffset];
  for(uint32 i = 0; i < 4; i++)
    mpe.commrecv[i] = ((uint32)p[i * 4] << 24) | ((uint32)p[i * 4 + 1] << 16) | ((uint32)p[i * 4 + 2] << 8) | (uint32)p[i * 4 + 3];
  mpe.comminfo = (mpe.comminfo & 0xFFU) | ((readOffset == 0 ? CDI_STATUS_TOP_BYTE : 0) << 16);
  mpe.commctl &= ~(COMM_SOURCE_ID_BITS);
  mpe.commctl |= (COMM_RECV_BUFFER_FULL_BIT | (COMM_ID_CDI << 16));
  mpe.TriggerInterrupt(INT_COMMRECV);

  readSent++;
  readOffset += 16;
  if(readOffset == RAW_SECTOR_SIZE)
  {
    readOffset = 0;
    readSector++;
    if(bReadLimited && (--readRemaining == 0))
      StopReading();
  }
}

uint8* SystemRAM(const uint32 address)
{
  return &nuonEnv.systemBusDRAM[address & SYSTEM_BUS_VALID_MEMORY_MASK];
}

uint8* MPE3Local(const uint32 address)
{
  return (uint8*)nuonEnv.GetPointerToMemory(3, address, false);
}

// size bytes of main bus memory at address, or nullptr outside it
const uint8* MainBus(const uint32 address, const uint32 size)
{
  if(address < MAIN_BUS_BASE || address - MAIN_BUS_BASE > MAIN_BUS_SIZE - size)
    return nullptr;
  return &nuonEnv.mainBusDRAM[address - MAIN_BUS_BASE];
}

uint32 Read32(const uint32 address)
{
  //system bus, other bus or MPE3 local memory
  return SwapBytes(*(const uint32*)nuonEnv.GetPointerToMemory(3, address & ~3U, false));
}

void SetAudioDMA(const uint32 ctrl)
{
  audioDMACtrl = ctrl;
  const uint32 bufferBytes = nuonEnv.GetBufferSize(ctrl);
  const uint32 ints = ENABLE_WRAP_INT | ENABLE_HALF_INT;
  if(!(ctrl & ENABLE_AUDIO_DMA) || !bufferBytes || ((ctrl & ints) != ints))
  {
    bAudio = false;
    return;
  }
  if(bAudio)
    return;

  //bytes per sample and offset of the right channel by mode (bits 13 and 4-3)
  switch(((ctrl >> 11) & 4U) | ((ctrl >> 3) & 3U))
  {
    case 0: audioFrameBytes = 4; audioRightOffset = 2; break;  //two 16 bit
    case 1: audioFrameBytes = 8; audioRightOffset = 2; break;  //four 16 bit
    case 2: audioFrameBytes = 8; audioRightOffset = 4; break;  //two 32 bit
    case 3: audioFrameBytes = 16; audioRightOffset = 2; break; //eight 16 bit
    case 7: audioFrameBytes = 16; audioRightOffset = 4; break; //four 32 bit
    default: audioFrameBytes = 32; audioRightOffset = 4; break; //eight 32 bit
  }
  audioHalfFrames = (bufferBytes / audioFrameBytes) >> 1;

  //host output: 16-bit stereo periods of one half buffer each
  delete[] audioPeriod;
  audioPeriod = new uint8[audioHalfFrames * 4];
  nuonEnv.nuonAudioPlaybackRate = AUDIO_RATE;
  nuonEnv.nuonAudioBufferSize = audioHalfFrames * 8;
  nuonEnv.RestartAudio();
  nuonEnv.MuteAudio(false);

  audioStart = PETime();
  audioDue = 0;
  audioRaised = 0;
  bAudio = true;
}

void PumpAudio(const bool bRefresh)
{
  if(bRefresh)
    audioDue = ((PETime() - audioStart) * AUDIO_RATE) / ((uint64)audioHalfFrames * 1000000);

  if(audioRaised >= audioDue)
    return;

  //more than a second behind: drop the backlog
  if((audioDue - audioRaised) * audioHalfFrames > AUDIO_RATE)
    audioRaised = audioDue - 1;

  //the previous interrupt has not been taken yet by an MPE that enables it
  for(uint32 i = 0; i < 4; i++)
    if(nuonEnv.mpe[i].intsrc & nuonEnv.mpe[i].inten1 & INT_AUDIO)
      return;

  //the half just played goes to the host
  const uint8* src = (const uint8*)nuonEnv.GetPointerToMemory(0, audioDMABase, false) + ((audioRaised & 1) ? audioHalfFrames * audioFrameBytes : 0);
  uint8* dst = audioPeriod;
  //32-bit samples that the serial interface sends right aligned carry 24 bits in bits 23-0
  const uint32 msb = ((audioRightOffset == 4) && !(audioSSCtrl & AUDIO_SS_LEFT_ALIGN)) ? 1 : 0;
  for(uint32 i = 0; i < audioHalfFrames; i++, src += audioFrameBytes, dst += 4)
  {
    dst[0] = src[msb];
    dst[1] = src[msb + 1];
    dst[2] = src[audioRightOffset + msb];
    dst[3] = src[audioRightOffset + msb + 1];
  }
  //no room in the host ring yet: the same half goes out at the next pump (the PE waits for its
  //interrupt meanwhile) instead of being dropped
  if(!nuonEnv.PushAudioPeriod(audioPeriod))
    return;

  audioRaised++;
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].TriggerInterrupt(INT_AUDIO);
}

void SetVideoInterruptLine(const uint32 line)
{
  vidVint = line;
  bVidVintNew = true;
  if(!nuonEnv.bPEVideoInterrupt)
  {
    videoStart = PETime();
    videoLine = 0;
    videoLastLine = 0;
    nuonEnv.bPEVideoInterrupt = true;
  }
}

void SetVDGRegister(const uint32 reg, const uint32 data, const bool bMode2)
{
  if(bMode2)
    vdgRegs2[reg & 0x3FU] = data;
  if(bMode2 && (reg == VDG2_CTRL1))
    vdgCtrl1 = data;
  else if(bMode2 && (reg == VDG2_OSD_HSTART))
    vdgOsdHstart = data;
  else if(bMode2 && (reg == VDG2_OSD_HEND))
    vdgOsdHend = data;
  else if(bMode2 && (reg == VDG2_OSD_VSTART))
    vdgOsdVstart = data;
  else if(bMode2 && (reg == VDG2_OSD_VEND))
    vdgOsdVend = data;
  else if(bMode2 ? (reg == VDG2_PIX_VSTART) : (reg == VDG_PIX_VSTART))
    vdgPixVstart = data;
  else if(bMode2 ? (reg == VDG2_PIX_VEND) : (reg == VDG_PIX_VEND))
    vdgPixVend = data;
  else if(bMode2 ? (reg == VDG2_PIX_PLEN) : (reg == VDG_PIX_PLEN))
    vdgPixPlen = data;
}

void SetDMACRegister(const uint32 command)
{
  const uint32 channel = (command >> 28) & 3U;
  const uint32 reg = (command >> 24) & 0xFU;
  const uint32 data = command & 0xFFFFFFU;
  if(channel == DMAC_MAIN && reg == DMAC_BASE)
    dmacMainBase = data;
  else if(channel == DMAC_MAIN && reg == DMAC_BASE2)
    dmacMainBase2 = data;
  else if(channel == DMAC_MAIN && reg == DMAC_STEP)
    dmacMainStep = data;
  else if(channel == DMAC_MAIN && reg == DMAC_LINE)
    dmacMainLine = data;
  else if(channel == DMAC_MAIN && reg == DMAC_FETCH)
    dmacMainFetch = data;
  else if(channel == DMAC_OSD && reg == DMAC_BASE)
    dmacOsdBase = data;
  else if(channel == DMAC_SP && reg == DMAC_BASE)
    dmacSpBase = data;
  else if(channel == DMAC_HIGHLIGHT && reg == DMAC_BASE)
    dmacHighlightBase = data;
  else if((channel == DMAC_SP || channel == DMAC_HIGHLIGHT) && reg == DMAC_OFFSET)
  {
    //the last of the PE's writes for the field's SP, or for a highlight band
    SpField& field = spField[((videoLine % VIDEO_LINES) >= (VIDEO_LINES >> 1)) ? 1 : 0];
    if(channel == DMAC_SP)
    {
      spShown[&field - spField] = field;
      spFieldsSinceSetup[&field - spField] = 0;
      field.bValid = true;
      field.address = ((dmacSpBase << 7) & ~0xFFU) | (((data >> 14) & 0xFU) << 4) | ((vdgRegs2[VDG2_SP_ADDRESS] >> 4) & 0xFU);
      field.hstart = vdgRegs2[VDG2_SP_HSTART];
      field.hend = vdgRegs2[VDG2_SP_HEND];
      field.vstart = vdgRegs2[VDG2_SP_VSTART];
      field.vend = vdgRegs2[VDG2_SP_VEND];
      field.color = vdgRegs2[VDG2_SP_COLOR];
      field.contrast = vdgRegs2[VDG2_SP_CONTRAST];
      field.highlights.clear();
    }
    else
    {
      const uint32 address = ((dmacHighlightBase << 7) & ~0xFFU) | (((data >> 14) & 0xFU) << 4) | ((vdgRegs2[VDG2_SP_ADDRESS] >> 9) & 0xFU);
      SpHighlight hl;
      hl.vstart = vdgRegs2[VDG2_HL_VSTART];
      hl.vend = vdgRegs2[VDG2_HL_VEND];
      hl.entries = (std::min)(vdgRegs2[VDG2_HL_LONGS] >> 1, 4U);
      const uint8* const p = MainBus(address, hl.entries * 8);
      if(!p)
        hl.entries = 0;
      for(uint32 i = 0; i < hl.entries; i++)
        for(uint32 j = 0; j < 4; j++)
          hl.entry[i][j] = (uint16)((p[i * 8 + j * 2] << 8) | p[i * 8 + j * 2 + 1]);
      if(hl.entries && (hl.vend > hl.vstart) && (field.highlights.size() < 16))
        field.highlights.push_back(hl);
    }
  }
}

// Draws a field's subpicture into pixels (SP_WIDTH x SP_HEIGHT NUON 32-bit pixels), below what is
// there already.
void DrawSpField(const SpField& field, const uint32 bottom, uint32* const pixels)
{
  const uint32 mainHstart = VDG_FIRST_COLUMN;
  if(!field.bValid || (field.hstart < mainHstart) || (field.hend <= field.hstart) || (field.vstart < VDG_FIRST_LINE) || (field.vend < field.vstart))
    return;
  const uint8* const data = MainBus(field.address, 4);
  if(!data)
    return;
  const uint32 maxNibbles = (std::min)(SP_BUFFER_SIZE, MAIN_BUS_BASE + MAIN_BUS_SIZE - field.address) << 1;

  const uint32 x0 = (field.hstart - mainHstart) >> 2;
  const uint32 width = ((field.hend - field.hstart - 1) >> 2) + 1;
  uint32 nibble = 0;
  for(uint32 line = field.vstart; line < field.vend; line++)
  {
    const uint32 y = ((line - VDG_FIRST_LINE) << 1) + bottom;
    if(y >= SP_HEIGHT || nibble >= maxNibbles)
      return;

    //colours and contrasts at each x on this line
    const SpHighlight* hl = nullptr;
    for(const SpHighlight& h : field.highlights)
      if(line >= h.vstart && line < h.vend)
        hl = &h;

    uint32* const row = pixels + y * SP_WIDTH;
    uint32 x = 0;
    while(x < width)
    {
      //run lengths: 1 to 3 (1 nibble), 4 to 15 (2), 16 to 63 (3), 64 to 255 (4); 0 to the
      //end of the line
      uint32 code = 0;
      uint32 digits = 0;
      do
      {
        if(nibble >= maxNibbles)
          return;
        code = (code << 4) | ((data[nibble >> 1] >> ((nibble & 1) ? 0 : 4)) & 0xFU);
        nibble++;
        digits++;
      } while(digits < 4 && code < (1U << (2 * digits)));
      uint32 run = code >> 2;
      if(run == 0)
        run = width - x;
      run = (std::min)(run, width - x);
      const uint32 value = code & 3;
      for(uint32 i = 0; i < run; i++, x++)
      {
        const uint32 sx = x0 + x;
        if(sx >= SP_WIDTH)
          continue;
        uint32 color = field.color;
        uint32 contrast = field.contrast;
        if(hl)
          for(uint32 e = 0; e < hl->entries; e++)
            if(sx >= hl->entry[e][HL_FIRST_X] && sx < hl->entry[e][HL_END_X])
            {
              contrast = hl->entry[e][HL_CONTRAST];
              color = hl->entry[e][HL_COLOR];
            }
        const uint32 k = (contrast >> (value << 2)) & 0xFU;
        if(k == 0 || row[sx])
          continue;
        //CLUT entries hold Y, Cr, Cb, A in memory order, as a 32-bit pixel; A is transparency
        uint8* const pixel = (uint8*)&row[sx];
        memcpy(pixel, &vdgCLUT[SP_CLUT_FIRST + ((color >> (value << 2)) & 0xFU)], 3);
        pixel[3] = (uint8)(255 - (((k + 1) * 255) >> 4));
      }
    }
    //lines start on a byte
    nibble = (nibble + 1) & ~1U;
  }
}

// Composes the OSD (4-bit or 8-bit CLUT pixels) and the subpicture below it; false if the OSD
// cannot be drawn this way.
bool ComposeSp(const uint32 osdBase, const uint32 osdWidth, const uint32 osdHeight, const uint32 osdPixType, uint32* const pixels)
{
  memset(pixels, 0, SP_WIDTH * SP_HEIGHT * sizeof(uint32));
  if(osdBase)
  {
    if(osdPixType != 1 && osdPixType != 3)
      return false;
    const uint32 bytes = (osdPixType == 1) ? ((osdWidth + 1) >> 1) : osdWidth;
    const uint8* const osd = MainBus(osdBase, bytes * osdHeight);
    if(!osd)
      return false;
    const uint32 x0 = (vdgOsdHstart > VDG_FIRST_COLUMN) ? ((vdgOsdHstart - VDG_FIRST_COLUMN) >> 2) : 0;
    const uint32 y0 = (vdgOsdVstart > VDG_FIRST_LINE) ? ((vdgOsdVstart - VDG_FIRST_LINE) << 1) : 0;
    for(uint32 y = 0; y < osdHeight && y0 + y < SP_HEIGHT; y++)
      for(uint32 x = 0; x < osdWidth && x0 + x < SP_WIDTH; x++)
      {
        const uint8 b = osd[y * bytes + ((osdPixType == 1) ? (x >> 1) : x)];
        const uint32 index = (osdPixType == 1) ? ((x & 1) ? (b & 0xFU) : (b >> 4)) : b;
        //Y, Cr, Cb of 0 is transparent
        const uint32 c = vdgCLUT[index];
        uint8 ycrcb[4];
        memcpy(ycrcb, &c, 4);
        if(ycrcb[0] | ycrcb[1] | ycrcb[2])
          pixels[(y0 + y) * SP_WIDTH + x0 + x] = c;
      }
  }
  DrawSpField(spShown[0], 0, pixels);
  DrawSpField(spShown[1], 1, pixels);
  return true;
}

//the OSD channel the PE has set up, or none
void UpdateOsd()
{
  uint32 pixType = 0;
  switch((vdgCtrl1 >> 8) & 0x1FU)
  {
    case VDG_OSD_MODE_4BIT:
      pixType = 1;
      break;
    case VDG_OSD_MODE_8BIT:
      pixType = 3;
      break;
    default:
      pixType = 2;
      break;
  }
  const uint32 width = (vdgOsdHend > vdgOsdHstart) ? ((vdgOsdHend - vdgOsdHstart) >> 2) : 0;
  const uint32 height = (vdgOsdVend > vdgOsdVstart) ? ((vdgOsdVend - vdgOsdVstart) << 1) : 0;
  const uint32 base = dmacOsdBase << 7;
  const bool bOsd = (vdgCtrl1 & VDG_CTRL1_OSD_ENABLE) && base && width && height &&
    (width <= ALLOCATED_TEXTURE_WIDTH) && (height <= ALLOCATED_TEXTURE_HEIGHT);
  for(uint32 i = 0; i < 2; i++)
    if(!(vdgRegs2[VDG2_SP_CTRL] & VDG_SP_ENABLE) || (spFieldsSinceSetup[i] > SP_STALE_FIELDS))
      spField[i].bValid = spShown[i].bValid = false;
  if(spShown[0].bValid || spShown[1].bValid)
  {
    std::vector<uint32>& pixels = spPixels[spPixelsShown ^ 1];
    pixels.resize(SP_WIDTH * SP_HEIGHT);
    if(ComposeSp(bOsd ? base : 0, width, height, pixType, pixels.data()))
    {
      spPixelsShown ^= 1;
      VidShowPresentationOverlay(0, SP_WIDTH, SP_HEIGHT, 4, pixels.data());
      return;
    }
  }
  VidShowPresentationOverlay(bOsd ? base : 0, width, height, pixType);
}

//once per field: the main channel shows the frame the PE displays, the OSD channel the PE's OSD
void UpdateDisplay()
{
  const uint32 mode = vdgCtrl1 & 0x1FU;
  const bool bEnabled = (vdgCtrl1 & VDG_CTRL1_MAIN_ENABLE) != 0;
  if(!bEnabled && !(vdgCtrl1 & VDG_CTRL1_OSD_ENABLE) && !bDisplayTaken)
    return;
  bDisplayTaken = true;

  const uint32 width = vdgPixPlen >> 2;
  const uint32 height = (vdgPixVend > vdgPixVstart) ? ((vdgPixVend - vdgPixVstart) << 1) : 0;
  uint32 frame = 0;
  if(bEnabled && bDisplayFrameKnown && (mode >= VDG_MODE_MPEG_PROGRESSIVE) && (mode <= VDG_MODE_MPEG_INTERLACED + 1) &&
     width && height && (width <= ALLOCATED_TEXTURE_WIDTH) && (height <= ALLOCATED_TEXTURE_HEIGHT))
  {
    frame = Read32(PE_DISPLAY_FRAME);
    if((frame < MAIN_BUS_BASE) || ((frame - MAIN_BUS_BASE) + ((width * height * 3) >> 1) > MAIN_BUS_SIZE))
      frame = 0;
  }
  else if(bEnabled && dmacMainBase && (mode >= VDG_MODE_MPEG_PROGRESSIVE) && (mode <= VDG_MODE_MPEG_INTERLACED + 1) &&
     width && height && (width <= ALLOCATED_TEXTURE_WIDTH) && (height <= ALLOCATED_TEXTURE_HEIGHT))
  {
    //the frame the DMA controller fetches, scaled into the main channel's lines (letterbox)
    const uint32 step = dmacMainStep & ~1U;
    uint32 frameHeight = step ? (((height * step + (DMAC_STEP_ONE >> 1)) / DMAC_STEP_ONE) & ~1U) : height;
    if(frameHeight == 0 || frameHeight > ALLOCATED_TEXTURE_HEIGHT)
      frameHeight = height;
    const uint32 top = (vdgPixVstart > VDG_FIRST_LINE) ? ((vdgPixVstart - VDG_FIRST_LINE) << 1) : 0;
    const bool bLetterbox = (frameHeight != height) || top;
    const uint32 displayHeight = bLetterbox ? (std::max)(SP_HEIGHT, top + height) : height;
    //part of the frame's width scaled across the display (pan-scan, zoom)
    const uint32 stride = (dmacMainLine & 0x3FFU) << 4;
    const uint32 hstep = vdgRegs2[VDG2_MAIN_HSTEP];
    const uint32 hstart = vdgRegs2[VDG2_MAIN_HSTART];
    PresentationColumns columns = {};
    uint32 frameWidth = width;
    if(stride && (stride <= ALLOCATED_TEXTURE_WIDTH) && hstep && (stride != width || hstep != PRESENTATION_STEP_ONE || (hstart && hstart != VDG_FIRST_COLUMN)))
    {
      columns.stride = stride;
      columns.left = ((dmacMainFetch >> 14) & 0xFU) << 3;
      columns.shownWidth = (std::min)(width, stride - (std::min)(stride, columns.left));
      columns.step = hstep;
      columns.x = ((int32)hstart - (int32)VDG_FIRST_COLUMN) / 4;
      frameWidth = stride;
    }
    frame = dmacMainBase << 7;
    const uint32 chroma = dmacMainBase2 << 7;
    if((frame < MAIN_BUS_BASE) || ((frame - MAIN_BUS_BASE) + ((frameWidth * frameHeight * 3) >> 1) > MAIN_BUS_SIZE) || (displayHeight > ALLOCATED_TEXTURE_HEIGHT))
      frame = 0;
    if(frame)
    {
      const bool bChroma = (chroma >= MAIN_BUS_BASE) && ((chroma - MAIN_BUS_BASE) + ((frameWidth * frameHeight) >> 1) <= MAIN_BUS_SIZE);
      VidShowPresentationFrame(frame, frameWidth, displayHeight, mode >= VDG_MODE_MPEG_INTERLACED, bChroma ? chroma : 0, frameHeight,
        bLetterbox ? top : 0, bLetterbox ? height : 0, columns);
      UpdateOsd();
      return;
    }
  }
  VidShowPresentationFrame(frame, width, height, mode >= VDG_MODE_MPEG_INTERLACED);
  UpdateOsd();
}

void PumpVideo(const bool bRefresh)
{
  if(bRefresh)
    videoLine = ((PETime() - videoStart) * VIDEO_LINES_PER_SECOND_X1000) / 1000000000ull;

  if(videoLine <= videoLastLine)
    return;

  //more than a second behind: drop the backlog
  if(videoLine - videoLastLine > VIDEO_LINES * 60)
    videoLastLine = videoLine - 1;

  //first line after the last one checked whose counter (line % 525 + 1) is vidVint. The
  //handler programs the next line while the counter runs on from PE time; a line it
  //programs late (already passed by up to VIDEO_LATE_LINES) is taken as reached now
  //rather than in the next frame, as the emulated MPE cannot always answer within a line.
  const uint64 first = videoLastLine + 1;
  const uint64 target = (vidVint >= 1 && vidVint <= VIDEO_LINES) ? (vidVint - 1) : 0;
  const uint64 wait = (target + VIDEO_LINES - (first % VIDEO_LINES)) % VIDEO_LINES;
  uint64 hit = first + wait;
  if(bVidVintNew && (wait >= VIDEO_LINES - VIDEO_LATE_LINES))
    hit = videoLastLine;
  else if(hit > videoLine)
  {
    videoLastLine = videoLine;
    return;
  }

  //the interrupt is taken as raised on that line: a new line programmed in the
  //interrupt handler is compared from there on
  videoLastLine = hit;
  bVidVintNew = false;
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].TriggerInterrupt(INT_VIDTIMER);
}

void SetTimer(const uint32 which, const uint32 count)
{
  SystemTimer& t = timer[which];
  if(count & 0xFFFFFU)
  {
    t.clocks = (uint64)(timerPre + 1) * (uint64)((count & 0xFFFFFU) + 1);
    t.start = PETime();
    t.due = 0;
    t.raised = 0;
    t.bRunning = true;
  }
  else
    t.bRunning = false;
  //the main loop's host time timer is off while the PE runs it
  nuonEnv.timer_rate[which] = 0;
}

void PumpTimer(const uint32 which, const bool bRefresh)
{
  SystemTimer& t = timer[which];
  if(bRefresh)
    t.due = ((PETime() - t.start) * SYSTEM_CLOCKS_PER_USEC) / t.clocks;

  if(t.raised >= t.due)
    return;

  //more than a second behind: drop the backlog
  if((t.due - t.raised) * t.clocks > SYSTEM_CLOCKS_PER_USEC * 1000000)
    t.raised = t.due - 1;

  //the previous interrupt has not been taken yet (timer 0: by MPE3, which runs the PE's
  //clock; timer 1: by an MPE that enables it)
  const uint32 bit = timerInterrupt[which];
  if(which == 0)
  {
    if(nuonEnv.mpe[3].intsrc & bit)
      return;
  }
  else
  {
    for(uint32 i = 0; i < 4; i++)
      if(nuonEnv.mpe[i].intsrc & nuonEnv.mpe[i].inten1 & bit)
        return;
  }

  t.raised++;
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].TriggerInterrupt(bit);
}

void InvalidateCode()
{
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].bInvalidateInstructionCaches = true;
}

void Reply(const uint32 target, const uint32 source, const uint32 w0, const uint32 w1, const uint32 info = 0)
{
  if(target > 3)
    return;
  MPE& mpe = nuonEnv.mpe[target];
  if(mpe.commctl & COMM_RECV_BUFFER_FULL_BIT)
    return;
  mpe.commrecv[0] = w0;
  mpe.commrecv[1] = w1;
  mpe.commrecv[2] = 0;
  mpe.commrecv[3] = 0;
  mpe.comminfo = (mpe.comminfo & 0xFFU) | (info << 16);
  mpe.commctl &= ~(COMM_SOURCE_ID_BITS);
  mpe.commctl |= (COMM_RECV_BUFFER_FULL_BIT | (source << 16));
  mpe.TriggerInterrupt(INT_COMMRECV);
}

} // namespace

void PE_RefreshDisplay()
{
  if(bLoaded && nuonEnv.bPEVideoInterrupt)
    UpdateDisplay();
}

bool PE_IsLoaded()
{
  return bLoaded;
}

void PE_InitHALJumpTable()
{
  for(uint32 i = 0; i < HAL_ENTRIES; i++)
    PatchJumptable(HAL_JUMPTABLE_START + (i << 3), ROM_HAL_BASE + (i << 3));
}

void PE_Load(MPE &mpe)
{
  (void)mpe;
  //the player application runs the PE of its own firmware ROM
  const std::string& file = (nuonEnv.presentationEngineFile.empty() && PlayerROM_IsPlayerRunning()) ? nuonEnv.playerROMFile : nuonEnv.presentationEngineFile;
  if(bLoaded || file.empty())
    return;

  MPE& mpe3 = nuonEnv.mpe[3];

  memcpy(savedPETable, SystemRAM(PE_TABLE_START), PE_TABLE_SIZE);
  memcpy(savedHALTable, SystemRAM(HAL_JUMPTABLE_START), HAL_TABLE_SIZE);
  memcpy(savedIRAM, MPE3Local(MPE3_IRAM_START), MPE3_IRAM_SIZE);
  memcpy(savedDTRAM, MPE3Local(MPE3_DTRAM_START), MPE3_DTRAM_SIZE);
  savedMPE3 = { mpe3.intvec1, mpe3.intvec2, mpe3.intctl, mpe3.inten1, mpe3.inten2sel, mpe3.sp };
  savedTimerRate[0] = nuonEnv.timer_rate[0];
  savedTimerRate[1] = nuonEnv.timer_rate[1];
  timerPre = 0;
  timer[0].bRunning = false;
  timer[1].bRunning = false;
  ResetPETime();
  halTable = 0;
  audioDMABase = 0;
  audioDMACtrl = 0;
  audioSSCtrl = 0;
  bAudio = false;
  vidVint = 0;
  vdgCtrl1 = 0;
  vdgPixVstart = 0;
  vdgPixVend = 0;
  vdgPixPlen = 0;
  vdgOsdHstart = 0;
  vdgOsdHend = 0;
  vdgOsdVstart = 0;
  vdgOsdVend = 0;
  dmacMainBase = 0;
  dmacMainBase2 = 0;
  dmacMainStep = 0;
  dmacMainLine = 0;
  dmacMainFetch = 0;
  dmacOsdBase = 0;
  dmacSpBase = 0;
  dmacHighlightBase = 0;
  memset(vdgRegs2, 0, sizeof(vdgRegs2));
  for(uint32 i = 0; i < 2; i++)
  {
    spField[i].bValid = spShown[i].bValid = false;
    spField[i].highlights.clear();
    spShown[i].highlights.clear();
    spFieldsSinceSetup[i] = 0;
  }
  bDisplayTaken = false;
  displayField = ~0ull;
  cdiConfig = 0;
  memset(cdiRegister, 0, sizeof(cdiRegister));
  StopReading();

  //The image's placeholder sections for the firmware's own tables (BIOS, HAL) are not loaded;
  //its PE API jump table replaces the stub table. The image is an unpacked COFF file or the pe
  //file of a player firmware ROM.
  bool bImage;
  if(PlayerROM_IsImage(file.c_str()))
  {
    uint32 size;
    const uint8* const pe = PlayerROM_Load(file) ? PlayerROM_File("pe", size) : nullptr;
    bImage = pe && (mpe3.LoadCoffBuffer(pe, size) != 0);
  }
  else
    bImage = mpe3.LoadCoffFile(file.c_str(), false);
  if(!bImage)
  {
    memcpy(SystemRAM(PE_TABLE_START), savedPETable, PE_TABLE_SIZE);
    return;
  }

  for(uint32 i = 0; i < HAL_ENTRIES; i++)
    PatchJumptable(HAL_JUMPTABLE_START + (i << 3), ROM_HAL_BASE + (i << 3));
  if(PlayerROM_IsImage(file.c_str()))
    HAL_InstallROMEntries(mpe3);

  //the program's audio buffer is not played while the PE is loaded
  savedAudio = { nuonEnv.nuonAudioPlaybackRate, nuonEnv.nuonAudioBufferSize, nuonEnv.nuonAudioChannelMode,
                 nuonEnv.oldNuonAudioChannelMode, nuonEnv.pNuonAudioBuffer };
  nuonEnv.pNuonAudioBuffer = nullptr;

  bDisplayFrameKnown = (memcmp(SystemRAM(PE_DISPLAY_FRAME_CODE), PE_DISPLAY_FRAME_CODE_BYTES, sizeof(PE_DISPLAY_FRAME_CODE_BYTES)) == 0);

  InvalidateCode();
  bLoaded = true;
  nuonEnv.bPEPump = true;
}

void PE_Unload()
{
  if(!bLoaded)
    return;

  //The PE runs its own code on MPE0-2: stop it. The program restarts the media MPE
  //(MediaInitMPE) and its own MPEs afterwards.
  for(uint32 i = 0; i < 3; i++)
    nuonEnv.mpe[i].Halt();

  //Leave their comm interfaces as a reset would. A packet that the drive, the BDU or another MPE
  //delivered just before the unload would otherwise be taken as the first command by the program
  //that the game starts on that MPE next (Freefall: drive data in MPE1's receive buffer, read as a
  //DMA request by the game's MPE1 DMA server)
  for(uint32 i = 0; i < 3; i++)
  {
    MPE& m = nuonEnv.mpe[i];
    if((m.commctl & COMM_XMIT_BUFFER_FULL_BIT) && nuonEnv.pendingCommRequests)
      nuonEnv.pendingCommRequests--;
    m.commctl &= ~(COMM_RECV_BUFFER_FULL_BIT | COMM_SOURCE_ID_BITS | COMM_XMIT_BUFFER_FULL_BIT | COMM_XMIT_FAILED_BIT);
    m.intsrc &= ~(INT_COMMRECV | INT_COMMXMIT);
  }

  memcpy(SystemRAM(PE_TABLE_START), savedPETable, PE_TABLE_SIZE);
  memcpy(SystemRAM(HAL_JUMPTABLE_START), savedHALTable, HAL_TABLE_SIZE);
  memcpy(MPE3Local(MPE3_IRAM_START), savedIRAM, MPE3_IRAM_SIZE);
  memcpy(MPE3Local(MPE3_DTRAM_START), savedDTRAM, MPE3_DTRAM_SIZE);

  MPE& mpe3 = nuonEnv.mpe[3];
  mpe3.intvec1 = savedMPE3.intvec1;
  mpe3.intvec2 = savedMPE3.intvec2;
  mpe3.intctl = savedMPE3.intctl;
  mpe3.inten1 = savedMPE3.inten1;
  mpe3.inten2sel = savedMPE3.inten2sel;
  mpe3.sp = savedMPE3.sp;

  timer[0].bRunning = false;
  timer[1].bRunning = false;
  nuonEnv.bPEPump = false;
  StopReading();
  if(disc)
  {
    fclose(disc);
    disc = nullptr;
  }
  nuonEnv.timer_rate[0] = savedTimerRate[0];
  nuonEnv.timer_rate[1] = savedTimerRate[1];

  bAudio = false;
  nuonEnv.bPEVideoInterrupt = false;
  VidEndPresentation();
  const bool bRestartAudio = (nuonEnv.nuonAudioPlaybackRate != savedAudio.rate) || (nuonEnv.nuonAudioBufferSize != savedAudio.bufferSize);
  nuonEnv.nuonAudioPlaybackRate = savedAudio.rate;
  nuonEnv.nuonAudioBufferSize = savedAudio.bufferSize;
  nuonEnv.nuonAudioChannelMode = savedAudio.channelMode;
  nuonEnv.oldNuonAudioChannelMode = savedAudio.oldChannelMode;
  nuonEnv.pNuonAudioBuffer = savedAudio.buffer;
  if(bRestartAudio)
    nuonEnv.RestartAudio();

  InvalidateCode();
  bLoaded = false;
}

void PE_Reset()
{
  //the CD drive, used without the PE
  if(bCDPump)
  {
    nuonEnv.bPEPump = false;
    bCDPump = false;
  }
  if(bCD)
    StopReading();
  if(cdImage)
  {
    fclose(cdImage);
    cdImage = nullptr;
  }
  ain2Data = 0;
  ain2Special = 0;

  if(!bLoaded)
    return;

  memcpy(SystemRAM(PE_TABLE_START), savedPETable, PE_TABLE_SIZE);
  memcpy(SystemRAM(HAL_JUMPTABLE_START), savedHALTable, HAL_TABLE_SIZE);
  timer[0].bRunning = false;
  timer[1].bRunning = false;
  nuonEnv.timer_rate[0] = savedTimerRate[0];
  nuonEnv.timer_rate[1] = savedTimerRate[1];
  nuonEnv.bPEPump = false;
  nuonEnv.bPEVideoInterrupt = false;
  StopReading();
  if(disc)
  {
    fclose(disc);
    disc = nullptr;
  }
  bAudio = false;
  VidEndPresentation();
  InvalidateCode();
  bLoaded = false;
}

void PE_SetDiscImage(const std::string& file)
{
  PE_SetDiscFile(file);
  discFirstSector = DVD_DATA_AREA;
  bDiscImage = true;
  discSectors = 0;
  if(FILE* const f = DISC_FOPEN(file.c_str(), "rb"))
  {
    if(DISC_FSEEK(f, 0, SEEK_END) == 0)
    {
#if defined(_MSC_VER)
      const uint64 size = (uint64)_ftelli64(f);
#else
      const uint64 size = (uint64)ftello(f);
#endif
      discSectors = (uint32)(size / SECTOR_SIZE);
    }
    fclose(f);
  }
}

void PE_SetDiscFile(const std::string& file)
{
  if(file == discFile && !bDiscImage)
    return;
  discFile = file;
  discFirstSector = PE_DISC_FILE_SECTOR;
  bDiscImage = false;
  if(disc)
  {
    fclose(disc);
    disc = nullptr;
  }
}

void PE_Pump()
{
  //advance PE time and refresh the due counts every PE_TIME_STEP_CALLS calls
  const bool bRefresh = ((++pumpCalls % PE_TIME_STEP_CALLS) == 0);
  if(bRefresh)
    AdvancePETime();

  if(bReading)
    PumpDisc(bRefresh);

  if(bAudio)
    PumpAudio(bRefresh);

  if(nuonEnv.bPEVideoInterrupt)
  {
    PumpVideo(bRefresh);
    const uint64 field = (videoLine << 1) / VIDEO_LINES;
    if(bRefresh && (field != displayField))
    {
      displayField = field;
      for(uint32 i = 0; i < 2; i++)
        spFieldsSinceSetup[i]++;
      UpdateDisplay();
    }
  }

  for(uint32 i = 0; i < 2; i++)
    if(timer[i].bRunning)
      PumpTimer(i, bRefresh);
}

void PE_CallHal(MPE &mpe, const uint32 address)
{
  const uint32 offset = (address - ROM_HAL_BASE);
  if(!bLoaded)
    DriveLog("HAL $%04X from MPE%u return %08X r0 %08X r1 %08X r2 %08X r3 %08X\n", 0x6000 + offset, mpe.mpeIndex, mpe.rz, mpe.regs[0], mpe.regs[1], mpe.regs[2], mpe.regs[3]);
  switch(offset)
  {
    case 0x118:
      //current time: the clock the HAL table points to
      mpe.regs[0] = halTable ? Read32(Read32(halTable + 8)) : 0;
      return;
    case 0x148:
      //HAL table from the PE
      halTable = mpe.regs[0];
      mpe.regs[0] = 0;
      return;
    case 0x318:
      //drive command (DRIVESEEKPHYSICAL): r1 sector, r2 flags, r3 ECC blocks (16 sectors). Bit 0
      //sends the data through the CDI, bit 1 makes the CDI stop after r3 blocks and the first
      //sector of the next one (the demultiplexer knows a block is complete when that sector
      //arrives), $1000 leaves the CDI alone (the drive moves, the CDI keeps what it was told).
      //The command completes at once ($6350 returns 0).
      //While it waits for the first sector, the PE gives the same command again every 100 us or so:
      //the drive is there already and goes on reading (starting over, the sector would never come).
      if((mpe.regs[2] & 0x1000U) == 0)
      {
        if((mpe.regs[2] & 3U) == 1U && bReading && !bReadLimited && !bCD && (mpe.regs[1] == readFirst) && (readSector == readFirst))
          ;
        else if(mpe.regs[2] & 1U)
          StartReading(mpe.regs[1], (mpe.regs[2] & 2U) ? (mpe.regs[3] << 4) + 1 : 0);
        else
          StopReading();
      }
      else
        readSector = mpe.regs[1];
      mpe.regs[0] = 0;
      return;
    case 0x320:
      //CD: play from the absolute sector address in r1 (sector number + 150)
      if(!bLoaded)
        StartReadingCD(mpe.regs[1]);
      mpe.regs[0] = 0;
      return;
    case 0x328:
    case 0x330:
      //drive stop / pause
      StopReading();
      mpe.regs[0] = 0;
      return;
    case 0x388:
      //CD: pause
      if(bCD)
        StopReading();
      mpe.regs[0] = 0;
      return;
    case 0x378:
      //disc type (DRIVEGETDETECTEDDISKTYPE): for a clip, 0 starts the drive as the PE needs it; the
      //player application gets the type of its disc
      mpe.regs[0] = PlayerROM_IsPlayerRunning() ? (uint32)HAL_DetectedDiscType() : 0;
      return;
    default:
      //the HAL model, or report success
      if(!HAL_Call(mpe, offset))
        mpe.regs[0] = 0;
      return;
  }
}

bool PE_CommDevice(const uint32 source, const uint32 target, const uint32 packet[4])
{
  //audio input channel 2 set-up, with or without the PE
  if((target == COMM_ID_AUDIO) && (packet[0] >> 31))
  {
    const uint32 reg = packet[0] & 0xFFFFU;
    if(reg == AIN2_DATA)
    {
      DriveLog("ain2Data %08X from MPE%u\n", packet[1], source);
      ain2Data = packet[1];
      return true;
    }
    if(reg == AIN2_SPECIAL)
    {
      DriveLog("ain2Special %08X from MPE%u\n", packet[1], source);
      ain2Special = packet[1];
      return true;
    }
  }

  if(!bLoaded)
    return false;

  if(target == 0x45)
  {
    //miscellaneous IO interface: bit 31 clear is a register read, which is answered with
    //the register address in bits 16-31 (read status 0) and the data
    const uint32 reg = packet[0] & 0xFFFFU;
    if(!(packet[0] >> 31))
      Reply(source, 0x45, reg << 16, 0);
    else if(reg == 0)
      timerPre = packet[1] & 0xFFU;
    else if(reg <= 2)
      SetTimer(reg - 1, packet[1]);
    return true;
  }

  if(target == COMM_ID_VDG)
  {
    //video display generator. Mode 1: register writes (bit 31) in long words 0/1 and 2/3.
    //Mode 2: four register writes. The vertical interrupt line and the main channel set-up
    //are taken here, everything goes on to the display emulation.
    if(packet[0] & VDG_MODE2)
    {
      //long words with bit 31 set are not register writes
      for(uint32 i = 0; i < 4; i++)
        if(!(packet[i] >> 31))
          SetVDGRegister((packet[i] >> 24) & 0x3FU, packet[i] & 0xFFFFFFU, true);
      return false;
    }
    for(uint32 i = 0; i < 4; i += 2)
      if(packet[i] >> 31)
      {
        if((packet[i] & 0xFFFFU) == VDG_VID_VINT)
          SetVideoInterruptLine(packet[i + 1]);
        else
          SetVDGRegister(packet[i] & 0xFFFFU, packet[i + 1], false);
      }
    return false;
  }

  if(target == COMM_ID_AUDIO)
  {
    //audio output interface: bit 31 clear is a register read, answered like the
    //miscellaneous IO interface; the DMA fetch pointer follows the played half buffers
    const uint32 reg = packet[0] & 0xFFFFU;
    if(!(packet[0] >> 31))
      Reply(source, COMM_ID_AUDIO, reg << 16, (reg == AUDIO_DMA_POINTER && bAudio) ? (uint32)((audioRaised & 1) * audioHalfFrames * audioFrameBytes) : 0);
    else if(reg == AUDIO_SS_CTRL)
      audioSSCtrl = packet[1];
    else if(reg == AUDIO_DMA_BASE)
      audioDMABase = packet[1];
    else if(reg == AUDIO_DMA_CTRL)
      SetAudioDMA(packet[1]);
    return true;
  }

  if(target == COMM_ID_CDI)
  {
    const uint32 code = nuonEnv.mpe[source].comminfo & 0xF0U;
    if(code == CDI_QUERY)
      Reply(source, COMM_ID_CDI, cdiConfig, 0, CDI_QUERY);
    else if(code == CDI_CONFIG)
    {
      cdiConfig = packet[0];
      //soft reset drops the data in flight
      if(cdiConfig & 1U)
        readOffset = 0;
    }
    else if(code == CDI_REGISTER && (packet[0] >> 31))
    {
      cdiRegister[packet[0] & 0xFU] = packet[1];
      //register 3 = 6: report the copyright management information (CPR_MAI) of the last sector
      //header. Long words 2 and 3 of the reply hold it; a disc without CSS has none.
      if((packet[0] & 0xFU) == CDI_COMMAND && packet[1] == CDI_COMMAND_READ_CPR_MAI)
        Reply(source, COMM_ID_CDI, packet[0], 0, CDI_REGISTER);
    }
    return true;
  }

  if(target == 0x47)
  {
    //DMA controller: up to four commands; the MCU semaphore commands and every command with
    //bit 31 set are answered with one packet
    static uint8 semaphores[256];
    static uint8 semaphoreRegister;
    for(uint32 i = 0; i < 4; i++)
      if(!(packet[i] >> 30))
        SetDMACRegister(packet[i]);
    for(uint32 i = 0; i < 4; i++)
    {
      const uint32 command = packet[i];
      const uint32 adx = (command >> 16) & 0xFFU;
      const uint8 mask = (uint8)(command & 0xFFU);
      uint32 result;
      switch(command >> 25)
      {
        case 0x78: //mcuTS
          result = semaphores[adx] & mask;
          semaphores[adx] |= mask;
          break;
        case 0x79: //mcuTC
          result = semaphores[adx] & mask;
          semaphores[adx] &= ~mask;
          break;
        case 0x7A: //mcuTSreg
          result = semaphoreRegister & mask;
          semaphoreRegister |= mask;
          break;
        case 0x7B: //mcuTCreg
          result = semaphoreRegister & mask;
          semaphoreRegister &= ~mask;
          break;
        default:
          if(!(command >> 31))
            continue;
          result = 0;
          break;
      }
      Reply(source, 0x47, result, 0);
      break;
    }
    return true;
  }

  return false;
}
