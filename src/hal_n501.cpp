#include "basetypes.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include "hal_n501.h"
#include "byteswap.h"
#include "mpe.h"
#include "NuonEnvironment.h"
#include "player_rom.h"

extern NuonEnvironment nuonEnv;

namespace
{
const char* const entryNames[HAL_NAMED_ENTRIES] = {
  "DACGETSUPPORTEDSAMPLERATES", // $000
  "DACINSTALL", // $008
  "DACMUTE", // $010
  "DACRESET", // $018
  "DACSETDEEMPHASIS", // $020
  "DACSETSAMPLERATE", // $028
  "DACSETSAMPLEWIDTH", // $030
  "DENCBLACKLEVEL", // $038
  "DENCCANCELAPS", // $040
  "DENCCOLORBARS", // $048
  "DENCINSTALL", // $050
  "DENCSETAPS", // $058
  "DENCWIDESCREEN", // $060
  "DENC_CC_EVENFIELD", // $068
  "DENC_CC_ODDFIELD", // $070
  "DENC_CC_ON", // $078
  "DENC_CC_ENABLE", // $080
  "DENC_CC_NTSC", // $088
  "DENC_CC_PAL", // $090
  "FLASHERASE", // $098
  "FLASHGETINFO", // $0A0
  "FLASHGETSTATUS", // $0A8
  "FLASHINSTALL", // $0B0
  "FLASHREAD", // $0B8
  "FLASHRESET", // $0C0
  "FLASHTIMECLIENT", // $0C8
  "FLASHWRITE", // $0D0
  "HALCOLDBOOT", // $0D8
  "HALCOMMSEND", // $0E0
  "HALDMABILINEAR", // $0E8
  "HALDMALINEAR", // $0F0
  "HALDISABLETIMECLIENT", // $0F8
  "HALENABLETIMECLIENT", // $100
  "HALEXAMINEPACKET", // $108
  "HALGETSCRATCHBUFFER", // $110
  "HALGETTIMER", // $118
  "HALREADINDMA", // $120
  "HALREADSCALARDMA", // $128
  "HALREGISTERCOMMANDHANDLER", // $130
  "HALREGISTERTIMECLIENT", // $138
  "HALRUNCOMPONENTS", // $140
  "HALSETUP", // $148
  "HALWRITEOUTDMA", // $150
  "HALWRITESCALARDMA", // $158
  "HALBYTECOPY", // $160
  "I2CCANCELREQUEST", // $168
  "I2CCANCELREQUESTINT", // $170
  "I2CGETSTATUS", // $178
  "I2CGETSTATUSINT", // $180
  "I2CINSTALL", // $188
  "I2CMASTERREAD", // $190
  "I2CMASTERINT", // $198
  "I2CMASTERWRITE", // $1A0
  "I2CMASTERWRITEINT", // $1A8
  "LOADCOMPONENT", // $1B0
  "NVGETSIZE", // $1B8
  "NVGETSTATUS", // $1C0
  "NVINSTALL", // $1C8
  "NVREAD", // $1D0
  "NVRESET", // $1D8
  "NVTIMECLIENT", // $1E0
  "NVWRITE", // $1E8
  "RUNCOMPONENTS", // $1F0
  "SIINSTALL", // $1F8
  "SIGETSTATUS", // $200
  "SIRESET", // $208
  "SILOADSETTINGS", // $210
  "SISTORESETTINGS", // $218
  "SIGETSETTINGLENGTH", // $220
  "SIGETSETTING", // $228
  "SISETSETTING", // $230
  "NPINSTALL", // $238
  "NPDELAY", // $240
  "NPREAD", // $248
  "NPWRITE", // $250
  "NPWRITEDIRECT", // $258
  "NPWRITECMD", // $260
  "NPNEWDRIVER", // $268
  "TRAYINSTALL", // $270
  "TRAYNUMOFDISC", // $278
  "TRAYGETSTATUS", // $280
  "TRAYOPEN", // $288
  "TRAYCLOSE", // $290
  "TRAYSELECT", // $298
  "IRINSTALL", // $2A0
  "IRRESET", // $2A8
  "IRFLUSH", // $2B0
  "IRSETPOLLRATE", // $2B8
  "IRSETMODE", // $2C0
  "IRGETMODE", // $2C8
  "IRGETSTATUS", // $2D0
  "IRGETKEY", // $2D8
  "FLINSTALL", // $2E0
  "FLRESET", // $2E8
  "FLSETMODE", // $2F0
  "FLGETMODE", // $2F8
  "FLSENDRAW", // $300
  "FLUPDATE", // $308
  "DRIVEINSTALL", // $310
  "DRIVESEEKPHYSICAL", // $318
  "DRIVESEEKABSOLUTE", // $320
  "DRIVESTAYATLOCATION", // $328
  "DRIVESTOP", // $330
  "DRIVEDETECTDISKTYPE", // $338
  "DRIVECONFIGURECDI", // $340
  "DRIVEREADSTATUS", // $348
  "DRIVEGETSTATUS", // $350
  "DRIVECONTROL", // $358
  "I2CRESET", // $360
  "I2CMASTERWRITETHENREAD", // $368
  "HALTIMECLIENTSLEEP", // $370
  "DRIVEGETDETECTEDDISKTYPE", // $378
  "DRIVESETLAYERENDSECTOR", // $380
  "DRIVEFREEZECDI", // $388
  "NPCONFIGURING", // $390
  "DACSETI2SMODE", // $398
  "HALRUNSINGLECOMPONENT", // $3A0
  "HALGETVERSION", // $3A8
  "NPGREEDY", // $3B0
  "POWERINSTALL", // $3B8
  "POWERGETCAPS", // $3C0
  "POWEROFF", // $3C8
  "POWERSLEEP", // $3D0
  "POWERRESET", // $3D8
  "FLASHERASEMULTIPLE", // $3E0
  "HALIOCTL", // $3E8
  "FLDISPLAYMESSAGE", // $3F0
  "CLOCKINSTALL", // $3F8
  "CLOCKRESET", // $400
  "CLOCKSETTIME", // $408
  "CLOCKGETTIME", // $410
  "TRAYSETMODE", // $418
  "DENCENABLEAPS", // $420
  "HALSYNCCACHE", // $428
  "UARTCANCELREQUEST", // $430
  "UARTCANCELREQUESTINT", // $438
  "UARTGETSTATUS", // $440
  "UARTGETSTATUSINT", // $448
  "UARTINSTALL", // $450
  "UARTMASTERREAD", // $458
  "UARTMASTERREADINT", // $460
  "UARTMASTERWRITE", // $468
  "UARTMASTERWRITEINT", // $470
  "DEBUGINSTALL", // $478
  "DEBUGPUTSTRING", // $480
  "DEBUGGETSTRING", // $488
  "DEBUGSETUPPACKETLOG", // $490
  "DEBUGADDPACKET", // $498
  "DEBUGGETPACKET", // $4A0
  "DEBUGPRINTPACKETLOG", // $4A8
  "SYSTEMSETREGISTER", // $4B0
  "SYSTEMGETREGISTER", // $4B8
  "SYSTEMINITREGISTER", // $4C0
  "DRIVESETDISKMODE", // $4C8
  "DEBUGPUTCHAR", // $4D0
  "HALCOMMSENDASYNC", // $4D8
  "DENCGETVIDEOSYSTEM", // $4E0
  "DENCSETVIDEOSYSTEM", // $4E8
  "DENCGETATTRIBUTE", // $4F0
  "DENCSETATTRIBUTE", // $4F8
  "DRIVETRAYNOTIFICATION", // $500
  "UARTMASTERWRITETHEN", // $508
  "IRGETEXTCONTROLEVENT", // $510
  "SILOADDEFAULTSETTINGS", // $518
  "IRGENERATEEXTCONTROLEVENT", // $520
  "IRKBDFLUSH", // $528
  "IRKBDGETSTATE", // $530
  "IRKBDSETSTATE", // $538
  "IRKBDGETSTATUS", // $540
  "IRKBDSETMODE", // $548
  "IRKBDGETMODE", // $550
  "IRKBDGETKEY", // $558
  "IRKBDGETTRANSLATION", // $560
  "IRKBDSETTRANSLATION", // $568
  "DRIVERUNCDI", // $570
  "DRIVEPREPARECSS", // $578
  "DRIVERRUNCSS", // $580
  "DRIVEREADCSSKEY", // $588
  "DRIVESETCSSKEY", // $590
  "DRIVEWRITECSSKEY", // $598
  "HALLOCKALLTIMECLIENTS", // $5A0
  "HALUNLOCKALLTIMECLIENTS", // $5A8
  "HALSHUTDOWN", // $5B0
  "HALREGISTERSHUTDOWN", // $5B8
};

bool bReported[HAL_NAMED_ENTRIES];

// Settings image layout of the Samsung DVD-N501 HAL 1.3.52 (sysinfo): length and offset of each setting
struct Setting
{
  uint8 length;
  uint8 offset;
};
constexpr Setting settingLayout[32] = {
  {4, 0x00}, {4, 0x0C}, {1, 0x10}, {1, 0x11}, {1, 0x12}, {1, 0x13}, {1, 0x14}, {1, 0x15},
  {6, 0x18}, {6, 0x1E}, {2, 0x24}, {2, 0x26}, {2, 0x28}, {2, 0x2A}, {1, 0x2C}, {1, 0x2D},
  {2, 0x2E}, {2, 0x30}, {2, 0x32}, {2, 0x34}, {2, 0x36}, {4, 0x38}, {2, 0x3C}, {80, 0x40},
  {2, 0x90}, {2, 0x92}, {1, 0x16}, {1, 0x17}, {1, 0x3E}, {4, 0x94}, {2, 0x98}, {2, 0x9A}
};
constexpr uint32 SETTINGS_SIZE = 156;
constexpr uint32 SETTINGS_NV_START = 4;     // image bytes 4-143 are kept in the EEPROM
constexpr uint32 SETTINGS_NV_LENGTH = 140;
constexpr uint32 NV_SETTINGS_OFFSET = 16;   // at EEPROM bytes 16-155
constexpr uint32 NV_SIZE = 256;

uint8 settings[SETTINGS_SIZE];
uint8 nv[NV_SIZE];
bool bNVLoaded;

std::string NVFileName()
{
  return nuonEnv.playerROMFile.empty() ? std::string() : nuonEnv.playerROMFile + ".nv";
}

void PutDefaultSettings();

// The EEPROM file. Without one the chip holds the HAL's default settings, as a player has them
// from the factory (a blank chip makes the player ask for the parental password).
void LoadNV()
{
  if(bNVLoaded)
    return;
  bNVLoaded = true;
  memset(nv, 0xFF, sizeof(nv));
  const std::string name = NVFileName();
  if(!name.empty())
    if(FILE* const f = fopen(name.c_str(), "rb"))
    {
      fread(nv, 1, sizeof(nv), f);
      fclose(f);
      return;
    }
  PutDefaultSettings();
  memcpy(&nv[NV_SETTINGS_OFFSET], &settings[SETTINGS_NV_START], SETTINGS_NV_LENGTH);
}

void StoreNV()
{
  const std::string name = NVFileName();
  if(!name.empty())
    if(FILE* const f = fopen(name.c_str(), "wb"))
    {
      fwrite(nv, 1, sizeof(nv), f);
      fclose(f);
    }
}

void Put8(const uint32 offset, const uint8 value)
{
  settings[offset] = value;
}

void Put16(const uint32 offset, const uint16 value)
{
  settings[offset] = (uint8)(value >> 8);
  settings[offset + 1] = (uint8)value;
}

// The fields the HAL sets in every settings image it builds
void PutFixedFields()
{
  Put16(0, 0x0000);
  Put16(2, 0x0100);
  Put16(144, 1);
  Put16(146, 1);
  Put16(148, 0);
  Put16(150, 0x0FA0);
  Put16(152, 1);
  Put16(154, 1);
}

uint8* Guest(const MPE& mpe, const uint32 address)
{
  return (uint8*)nuonEnv.GetPointerToMemory(mpe.mpeIndex, address, false);
}

void PutGuest32(const MPE& mpe, const uint32 address, const uint32 value)
{
  uint8* const p = Guest(mpe, address);
  p[0] = (uint8)(value >> 24);
  p[1] = (uint8)(value >> 16);
  p[2] = (uint8)(value >> 8);
  p[3] = (uint8)value;
}

// HAL entry offsets
constexpr uint32 HAL_NVGETSIZE = 0x1B8;
constexpr uint32 HAL_NVGETSTATUS = 0x1C0;
constexpr uint32 HAL_NVINSTALL = 0x1C8;
constexpr uint32 HAL_NVREAD = 0x1D0;
constexpr uint32 HAL_NVRESET = 0x1D8;
constexpr uint32 HAL_NVWRITE = 0x1E8;
constexpr uint32 HAL_SIINSTALL = 0x1F8;
constexpr uint32 HAL_SIGETSTATUS = 0x200;
constexpr uint32 HAL_SIRESET = 0x208;
constexpr uint32 HAL_SILOADSETTINGS = 0x210;
constexpr uint32 HAL_SISTORESETTINGS = 0x218;
constexpr uint32 HAL_SIGETSETTINGLENGTH = 0x220;
constexpr uint32 HAL_SIGETSETTING = 0x228;
constexpr uint32 HAL_SISETSETTING = 0x230;
constexpr uint32 HAL_SILOADDEFAULTSETTINGS = 0x518;
constexpr uint32 HAL_IRINSTALL = 0x2A0;
constexpr uint32 HAL_IRRESET = 0x2A8;
constexpr uint32 HAL_IRFLUSH = 0x2B0;
constexpr uint32 HAL_IRSETPOLLRATE = 0x2B8;
constexpr uint32 HAL_IRSETMODE = 0x2C0;
constexpr uint32 HAL_IRGETMODE = 0x2C8;
constexpr uint32 HAL_IRGETSTATUS = 0x2D0;
constexpr uint32 HAL_IRGETKEY = 0x2D8;
constexpr uint32 HAL_IRGETEXTCONTROLEVENT = 0x510;
constexpr uint32 HAL_IRGENERATEEXTCONTROLEVENT = 0x520;
constexpr uint32 HAL_TRAYNUMOFDISC = 0x278;
constexpr uint32 HAL_TRAYGETSTATUS = 0x280;
constexpr uint32 HAL_DRIVEDETECTDISKTYPE = 0x338;
constexpr uint32 HAL_DRIVEGETSTATUS = 0x350;
constexpr uint32 HAL_DRIVECONTROL = 0x358;

// DRIVECONTROL commands with a reply: 4 reads 5 bytes of CD subcode Q into r1 ($FF: none, as on a DVD)
constexpr uint32 DRIVE_CONTROL_SUBCODE = 4;
constexpr uint32 DRIVE_SUBCODE_SIZE = 5;

// IR remote. The HAL decodes the remote's signal into a key number (0-79, the same in every mode
// the PE and the BIOS use): IRGETSTATUS says whether one is waiting, IRGETKEY stores it in 2 bytes
// (flags, key number) and returns 0, or -1 without one. The BIOS takes flag bit 7 as a release.
// Key numbers of the remote's keys:
constexpr uint8 IR_KEY_DIGIT_0 = 0;  // to 9
constexpr uint8 IR_KEY_STOP = 15;
constexpr uint8 IR_KEY_PLAY = 16;
constexpr uint8 IR_KEY_SKIP_PREV = 17;
constexpr uint8 IR_KEY_SKIP_NEXT = 18;
constexpr uint8 IR_KEY_FF = 19;
constexpr uint8 IR_KEY_FR = 20;
constexpr uint8 IR_KEY_DISPLAY = 24;
constexpr uint8 IR_KEY_ENTER = 29;
constexpr uint8 IR_KEY_CLEAR = 30;
constexpr uint8 IR_KEY_RETURN = 31;
constexpr uint8 IR_KEY_SETUP = 32;
constexpr uint8 IR_KEY_TITLE_MENU = 33;
constexpr uint8 IR_KEY_DISC_MENU = 34;
constexpr uint8 IR_KEY_ANGLE = 35;
constexpr uint8 IR_KEY_SUBTITLE = 36;
constexpr uint8 IR_KEY_AUDIO = 37;
constexpr uint8 IR_KEY_ZOOM = 45;
const struct { const char* name; uint8 key; } remoteKeyNames[] =
{
  { "0", 0 }, { "1", 1 }, { "2", 2 }, { "3", 3 }, { "4", 4 }, { "5", 5 }, { "6", 6 }, { "7", 7 }, { "8", 8 }, { "9", 9 },
  { "POWER", 11 }, { "OPEN", 13 }, { "STOP", IR_KEY_STOP }, { "PLAY", IR_KEY_PLAY }, { "PREV", IR_KEY_SKIP_PREV },
  { "NEXT", IR_KEY_SKIP_NEXT }, { "FF", IR_KEY_FF }, { "FR", IR_KEY_FR }, { "SLOW_FWD", 21 }, { "SLOW_REV", 22 },
  { "RESUME", 23 }, { "DISPLAY", IR_KEY_DISPLAY }, { "UP", 25 }, { "DOWN", 26 }, { "LEFT", 27 }, { "RIGHT", 28 },
  { "ENTER", IR_KEY_ENTER }, { "CLEAR", IR_KEY_CLEAR }, { "RETURN", IR_KEY_RETURN }, { "SETUP", IR_KEY_SETUP },
  { "TITLE", IR_KEY_TITLE_MENU }, { "MENU", IR_KEY_DISC_MENU }, { "ANGLE", IR_KEY_ANGLE }, { "SUBTITLE", IR_KEY_SUBTITLE },
  { "AUDIO", IR_KEY_AUDIO }, { "ZOOM", IR_KEY_ZOOM }, { "NUON", 47 }, { "VOLUME", 49 },
};
constexpr uint32 IR_QUEUE_SIZE = 16;
constexpr int VK_NUMPAD_0 = 0x60;
const struct { int vkey; uint8 key; } remoteKeys[] =
{
  { 0x0D, IR_KEY_ENTER },       // Enter
  { 0x08, IR_KEY_RETURN },      // Backspace
  { 0x20, IR_KEY_PLAY },        // Space
  { 0x24, IR_KEY_TITLE_MENU },  // Home
  { 'M', IR_KEY_DISC_MENU },
  { 0x23, IR_KEY_STOP },        // End
  { 0x21, IR_KEY_SKIP_PREV },   // Page Up
  { 0x22, IR_KEY_SKIP_NEXT },   // Page Down
  { 0xDB, IR_KEY_FR },          // [
  { 0xDD, IR_KEY_FF },          // ]
  { 'U', IR_KEY_SUBTITLE },
  { 'L', IR_KEY_AUDIO },
  { 'G', IR_KEY_ANGLE },
  { 'I', IR_KEY_DISPLAY },
  { 'Z', IR_KEY_ZOOM },
  { 'P', IR_KEY_SETUP },
  { 'C', IR_KEY_CLEAR },
};
std::mutex irLock;            // keys come from the frontend's thread
uint8 irQueue[IR_QUEUE_SIZE];
uint32 irHead, irCount;
uint32 irMode;

// TRAYGETSTATUS: 1 open, 2 closed, 3 opening, 4 closing
constexpr int32 TRAY_CLOSED = 2;
constexpr int32 DISC_NONE = -2;
constexpr int32 DISC_DVD = 0;
} // namespace

int32 HAL_DetectedDiscType()
{
  return PlayerROM_Disc().empty() ? DISC_NONE : DISC_DVD;
}

const char* HAL_EntryName(const uint32 offset)
{
  return ((offset & 7) == 0 && (offset >> 3) < HAL_NAMED_ENTRIES) ? entryNames[offset >> 3] : nullptr;
}

bool RemoteKey(const int vkey, const bool bDown)
{
  if(!PlayerROM_IsPlayerRunning())
    return false;
  int key = -1;
  if(vkey >= VK_NUMPAD_0 && vkey <= VK_NUMPAD_0 + 9)
    key = IR_KEY_DIGIT_0 + (vkey - VK_NUMPAD_0);
  for(const auto& k : remoteKeys)
    if(k.vkey == vkey)
      key = k.key;
  if(key < 0)
    return false;
  //a key press sends its code once
  if(bDown)
  {
    if(remoteKeyHook)
      remoteKeyHook((uint8)key);
    else
      RemotePress((uint8)key);
  }
  return true;
}

void (*remoteKeyHook)(uint8 key) = nullptr;

bool RemotePress(const uint8 key)
{
  if(!PlayerROM_IsPlayerRunning())
    return false;
  std::lock_guard<std::mutex> lock(irLock);
  if(irCount < IR_QUEUE_SIZE)
    irQueue[(irHead + irCount++) % IR_QUEUE_SIZE] = key;
  return true;
}

int RemoteKeyNumber(const char* const name)
{
  for(const auto& k : remoteKeyNames)
    if(_stricmp(k.name, name) == 0)
      return k.key;
  return -1;
}

const char* RemoteKeyName(const uint8 key)
{
  for(const auto& k : remoteKeyNames)
    if(k.key == key)
      return k.name;
  return nullptr;
}

void HAL_Reset()
{
  {
    std::lock_guard<std::mutex> lock(irLock);
    irCount = 0;
  }
  irMode = 0;
  bNVLoaded = false;
  HAL_SILoadSettings();
}

int32 HAL_SIGetSettingLength(const uint32 sis, uint32& length)
{
  if(sis >= 32)
    return EINVAL;
  length = settingLayout[sis].length;
  return 0;
}

int32 HAL_SIGetSetting(const uint32 sis, uint8* const dst, const uint32 length)
{
  if(sis >= 32)
    return EINVAL;
  const Setting& s = settingLayout[sis];
  if(length < s.length)
    return 91; // the buffer is too small
  memcpy(dst, &settings[s.offset], s.length);
  return 0;
}

int32 HAL_SISetSetting(const uint32 sis, const uint8* const src, const uint32 length)
{
  if(sis >= 32)
    return EINVAL;
  const Setting& s = settingLayout[sis];
  if(length < s.length)
    return 91;
  memcpy(&settings[s.offset], src, s.length);
  return 0;
}

int32 HAL_SILoadSettings()
{
  LoadNV();
  memset(settings, 0xFF, sizeof(settings));
  PutFixedFields();
  memcpy(&settings[SETTINGS_NV_START], &nv[NV_SETTINGS_OFFSET], SETTINGS_NV_LENGTH);
  return 0;
}

int32 HAL_SIStoreSettings()
{
  LoadNV();
  memcpy(&nv[NV_SETTINGS_OFFSET], &settings[SETTINGS_NV_START], SETTINGS_NV_LENGTH);
  StoreNV();
  return 0;
}

// The N501 HAL's defaults: menu language English, country US, parental password 9999; the
// fields it doesn't set stay $FF
int32 HAL_SILoadDefaultSettings()
{
  PutDefaultSettings();
  return 0;
}

namespace
{
void PutDefaultSettings()
{
  memset(settings, 0xFF, sizeof(settings));
  PutFixedFields();
  Put8(0x08, 0x0C);
  Put8(0x09, 0x88);
  memset(&settings[0x0C], 0, 4);
  Put8(0x10, 0x00);
  Put8(0x11, 0x0F);
  Put8(0x12, 0x30);
  Put8(0x13, 0x00);
  Put8(0x14, 0x01);
  Put8(0x15, 0x00);
  Put8(0x16, 0x00);
  Put8(0x17, 0x00);
  Put16(0x24, ('e' << 8) | 'n');
  Put16(0x26, 0x0000);
  Put16(0x28, ('U' << 8) | 'S');
  Put16(0x2A, 0x000F);
  Put8(0x2C, 0x00);
  Put8(0x2D, 0x02);
  Put16(0x2E, 0x4800);
  Put16(0x30, 0xFFFF);
  Put16(0x32, 0x0000);
  Put16(0x34, 0xFFFF);
  Put16(0x36, 0x0000);
  memcpy(&settings[0x38], "9999", 4);
  Put16(0x3C, 0xFFFF);
  Put8(0x3E, 0x00);
}

uint32 ReadBE16(const uint8* const p)
{
  return ((uint32)p[0] << 8) | p[1];
}

uint32 ReadBE32(const uint8* const p)
{
  return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | p[3];
}
} // namespace

void HAL_InstallROMEntries(MPE& mpe)
{
  //the HAL's jump table, as its init copies it to $80006000, is in its section romtext; the HAL
  //goes to $80760000 up, where the emulator's BIOS keeps its own code in place of romtext
  constexpr uint32 ROMTEXT_TABLE = 0x100;
  static const uint32 entries[] = { HAL_IRGETEXTCONTROLEVENT, HAL_IRGENERATEEXTCONTROLEVENT };
  static const char* const skip[] = { "romtext", "HALtab", nullptr };

  uint32 size;
  const uint8* const hal = PlayerROM_File("hal", size);
  if(!hal || size < 20)
    return;
  const uint8* romtext = nullptr;
  uint32 romtextSize = 0;
  const uint32 nscns = ReadBE16(hal + 2);
  for(uint32 i = 0, sh = 20 + ReadBE16(hal + 16); i < nscns && sh + 44 <= size; i++, sh += 44)
  {
    const uint32 sectionSize = ReadBE32(hal + sh + 16);
    const uint32 scnptr = ReadBE32(hal + sh + 20);
    if(strncmp((const char*)hal + sh, "romtext", 8) == 0 && !(ReadBE32(hal + sh + 40) & 0x00010000) &&
       scnptr <= size && sectionSize <= size - scnptr)
    {
      romtext = hal + scnptr;
      romtextSize = sectionSize;
    }
  }
  if(!romtext || romtextSize < ROMTEXT_TABLE + (HAL_NAMED_ENTRIES << 3) || !mpe.LoadCoffBuffer(hal, size, skip))
    return;
  for(const uint32 offset : entries)
    memcpy(nuonEnv.GetPointerToMemory(mpe.mpeIndex, HAL_TABLE_START + offset), romtext + ROMTEXT_TABLE + offset, 8);
}

bool HAL_Call(MPE& mpe, const uint32 offset)
{
  int32 result = 0;
  switch(offset)
  {
    case HAL_NVINSTALL:
    case HAL_NVRESET:
    case HAL_NVGETSTATUS:
    case HAL_SIINSTALL:
    case HAL_SIRESET:
    case HAL_SIGETSTATUS:
      break;
    case HAL_NVGETSIZE:
      result = NV_SIZE;
      break;
    case HAL_TRAYNUMOFDISC:
      result = 1;
      break;
    case HAL_TRAYGETSTATUS:
      result = TRAY_CLOSED;
      break;
    case HAL_DRIVEDETECTDISKTYPE:
    case HAL_DRIVEGETSTATUS:
      //detection done, drive ready
      break;
    case HAL_DRIVECONTROL:
      if(mpe.regs[0] == DRIVE_CONTROL_SUBCODE)
        memset(Guest(mpe, mpe.regs[1]), 0xFF, DRIVE_SUBCODE_SIZE);
      break;
    case HAL_IRINSTALL:
    case HAL_IRRESET:
    case HAL_IRSETPOLLRATE:
      break;
    case HAL_IRFLUSH:
    {
      std::lock_guard<std::mutex> lock(irLock);
      irCount = 0;
      break;
    }
    case HAL_IRSETMODE:
      if(mpe.regs[0] > 3)
        result = -1;
      else
        irMode = mpe.regs[0];
      break;
    case HAL_IRGETMODE:
      result = (int32)irMode;
      break;
    case HAL_IRGETSTATUS:
    {
      std::lock_guard<std::mutex> lock(irLock);
      result = (irCount != 0) ? 1 : 0;
      break;
    }
    case HAL_IRGETKEY:
    {
      std::lock_guard<std::mutex> lock(irLock);
      if(irCount == 0)
        result = -1;
      else
      {
        uint8* const p = Guest(mpe, mpe.regs[0]);
        p[0] = 0;
        p[1] = irQueue[irHead];
        irHead = (irHead + 1) % IR_QUEUE_SIZE;
        irCount--;
      }
      break;
    }
    case HAL_NVREAD:
    case HAL_NVWRITE:
    {
      //r0 buffer, r1 EEPROM offset, r2 length
      const uint32 start = mpe.regs[1];
      const uint32 length = mpe.regs[2];
      if(start > NV_SIZE || length > NV_SIZE - start)
      {
        result = -2;
        break;
      }
      LoadNV();
      if(offset == HAL_NVREAD)
        memcpy(Guest(mpe, mpe.regs[0]), &nv[start], length);
      else
      {
        memcpy(&nv[start], Guest(mpe, mpe.regs[0]), length);
        StoreNV();
      }
      break;
    }
    case HAL_SILOADSETTINGS:
      result = HAL_SILoadSettings();
      break;
    case HAL_SISTORESETTINGS:
      result = HAL_SIStoreSettings();
      break;
    case HAL_SILOADDEFAULTSETTINGS:
      result = HAL_SILoadDefaultSettings();
      break;
    case HAL_SIGETSETTINGLENGTH:
    {
      uint32 length = 0;
      result = HAL_SIGetSettingLength(mpe.regs[0], length);
      if(result == 0)
        PutGuest32(mpe, mpe.regs[1], length);
      break;
    }
    case HAL_SIGETSETTING:
      result = HAL_SIGetSetting(mpe.regs[0], Guest(mpe, mpe.regs[1]), mpe.regs[2]);
      break;
    case HAL_SISETSETTING:
      result = HAL_SISetSetting(mpe.regs[0], Guest(mpe, mpe.regs[1]), mpe.regs[2]);
      break;
    default:
      if((offset >> 3) < HAL_NAMED_ENTRIES && !bReported[offset >> 3])
      {
        bReported[offset >> 3] = true;
        const char* const name = HAL_EntryName(offset);
        fprintf(stderr, "HAL: %s ($%03X) not modelled: r0=%08X r1=%08X r2=%08X r3=%08X\n", name ? name : "?", (unsigned)offset,
          (unsigned)mpe.regs[0], (unsigned)mpe.regs[1], (unsigned)mpe.regs[2], (unsigned)mpe.regs[3]);
      }
      return false;
  }
  mpe.regs[0] = (uint32)result;
  return true;
}

// BIOS settings calls. Setting numbers with $71 in the top byte are the BIOS's own (none here).
constexpr uint32 BIOS_SETTING_TAG = 0x71000000;

void GetSystemSettingsB(MPE& mpe)
{
  PutGuest32(mpe, mpe.regs[0], 0);
  PutGuest32(mpe, mpe.regs[1], 0);
  mpe.regs[0] = 0;
}

void GetSystemSetting(MPE& mpe)
{
  const uint32 id = mpe.regs[0];
  mpe.regs[0] = ((id & 0xFF000000U) == BIOS_SETTING_TAG) ? EINVAL : (uint32)HAL_SIGetSetting(id, Guest(mpe, mpe.regs[1]), mpe.regs[2]);
}

void SetSystemSetting(MPE& mpe)
{
  const uint32 id = mpe.regs[0];
  mpe.regs[0] = ((id & 0xFF000000U) == BIOS_SETTING_TAG) ? EINVAL : (uint32)HAL_SISetSetting(id, Guest(mpe, mpe.regs[1]), mpe.regs[2]);
}

void GetSystemSettingLength(MPE& mpe)
{
  const uint32 id = mpe.regs[0];
  uint32 length = 0;
  const int32 result = ((id & 0xFF000000U) == BIOS_SETTING_TAG) ? EINVAL : HAL_SIGetSettingLength(id, length);
  if(result == 0)
    PutGuest32(mpe, mpe.regs[1], length);
  mpe.regs[0] = (uint32)result;
}

void LoadSystemSettings(MPE& mpe)
{
  mpe.regs[0] = (uint32)HAL_SILoadSettings();
}

void StoreSystemSettings(MPE& mpe)
{
  mpe.regs[0] = (uint32)HAL_SIStoreSettings();
}

void LoadDefaultSystemSettings(MPE& mpe)
{
  mpe.regs[0] = (uint32)HAL_SILoadDefaultSettings();
}
