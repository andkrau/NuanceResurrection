#ifndef HAL_N501_H
#define HAL_N501_H

#include "basetypes.h"

class MPE;

// Model of a NUON DVD player's hardware abstraction layer (HAL), for the player firmware of
// player_rom.h. The firmware's HAL is the layer that drives the board's chips (DAC, video
// encoder, flash, I2C, NVRAM, front panel, IR remote, tray, drive, UART). The presentation
// engine and the BIOS reach it through its jump table at $80006000, 8 bytes per entry; the
// emulator answers those entries here instead of running the HAL's code.
//
// Entry names are VM Labs' (HAL API), offsets count from $80006000.

constexpr uint32 HAL_TABLE_START = 0x80006000;
constexpr uint32 HAL_NAMED_ENTRIES = 184;

// Name of the HAL entry at this offset, or nullptr
const char* HAL_EntryName(const uint32 offset);
// Answers the HAL entry at this offset. Returns false if the model doesn't cover it (each such
// entry is reported once).
bool HAL_Call(MPE& mpe, const uint32 offset);
// Emulator reset: settings back to the NVRAM contents
void HAL_Reset();
// Loads the HAL of the player firmware ROM and points the entries the model leaves to it at its
// code: IRGETEXTCONTROLEVENT and IRGENERATEEXTCONTROLEVENT, which turn the remote's keys into the
// control events of VM Labs' DVD navigator (the program of a NUON enhanced movie). They call the
// other entries, the model's, through the jump table.
void HAL_InstallROMEntries(MPE& mpe);
// The player's IR remote: a keyboard key (Windows virtual key code) pressed or released. Numpad
// 0-9 are the digits, Enter ENTER, Backspace RETURN, Space PLAY, Home TITLE MENU, M DISC MENU,
// End STOP, Page Up/Down previous/next chapter, [ and ] fast reverse/forward, U SUBTITLE, L AUDIO,
// G ANGLE, I DISPLAY, Z ZOOM, P SETUP, C CLEAR. Returns true if the key is one of them and a
// player firmware is running; the HAL's IR entries hand the remote's key codes to the player.
bool RemoteKey(int vkey, bool bDown);
// One press of the remote's key with this key number (0-79); false if no player firmware is running
bool RemotePress(uint8 key);
// The remote's keys by name, as scripts give them: 0-9, POWER, OPEN, STOP, PLAY, PREV, NEXT, FF, FR,
// SLOW_FWD, SLOW_REV, RESUME, DISPLAY, UP, DOWN, LEFT, RIGHT, ENTER, CLEAR, RETURN, SETUP, TITLE, MENU,
// ANGLE, SUBTITLE, AUDIO, ZOOM, NUON, VOLUME. RemoteKeyNumber gives -1 for an unknown name,
// RemoteKeyName nullptr for a key number without a name.
int RemoteKeyNumber(const char* name);
const char* RemoteKeyName(uint8 key);
// While set, RemoteKey hands each key number pressed to this instead of pressing it: a frontend that
// changes its input only between frames presses it at the next frame (FrameLoop.h)
extern void (*remoteKeyHook)(uint8 key);
// Disc type the drive reports (DRIVEGETDETECTEDDISKTYPE): 0 for the DVD image in the player, -2
// for no disc. The N501 PE takes 1 as a dual layer DVD, 2 as a CD and 3 as a video CD.
int32 HAL_DetectedDiscType();

// System information (SI): the player's settings, 32 of them ("sis" numbers), each with a fixed
// length and place in a 156 byte settings image. Bytes 4-143 of the image are kept in the board's
// 256 byte serial EEPROM (24C02) at 16-155; the EEPROM is a file next to the player ROM.
// Results are 0 or an errno value; settings calls complete at once.
int32 HAL_SIGetSettingLength(const uint32 sis, uint32& length);
int32 HAL_SIGetSetting(const uint32 sis, uint8* const dst, const uint32 length);
int32 HAL_SISetSetting(const uint32 sis, const uint8* const src, const uint32 length);
int32 HAL_SILoadSettings();
int32 HAL_SIStoreSettings();
int32 HAL_SILoadDefaultSettings();

// The BIOS settings calls, which the firmware's BIOS passes to the HAL
void GetSystemSettingsB(MPE& mpe);
void GetSystemSetting(MPE& mpe);
void SetSystemSetting(MPE& mpe);
void GetSystemSettingLength(MPE& mpe);
void LoadSystemSettings(MPE& mpe);
void StoreSystemSettings(MPE& mpe);
void LoadDefaultSystemSettings(MPE& mpe);

#endif
