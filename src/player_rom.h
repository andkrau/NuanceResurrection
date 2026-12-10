#ifndef PLAYER_ROM_H
#define PLAYER_ROM_H

#include "basetypes.h"
#include <string>
#include <vector>

class MPE;

// Firmware ROM of a NUON DVD player: the 2 MB flash image the NUON reads at $F0000000, such as
// the Samsung DVD-N501's (an image the user supplies, named by [PlayerROM] in nuance.cfg).
//
// $F0000000-$F002FFFF hold the boot code and the BIOS. A NUONROM-DISK directory at $F0030000
// lists the player's own files, each at an offset from the directory:
//   hal     the hardware abstraction layer (COFF)
//   pe      the presentation engine, the DVD decoder (COFF)
//   target  the player application (COFF)
//   ui.dat  the player's menus, fonts and strings
// Sections of these COFF files with flag 0x00010000 hold raw deflate streams (MPE::LoadCoffBuffer).
//
// With the ROM configured, a video disc (VIDEO_TS, no NUON directory) starts the player instead
// of a game: ResolveGameFile returns the ROM's path and LoadNuonRomFile boots the player from it.
// So does a NUON enhanced movie: the player mounts the disc, finds NUON/nuon.run signed as an
// enhanced movie, and starts it with the BIOS call LoadGame (PlayerROM_LoadGame).

constexpr uint32 PLAYER_ROM_SIZE = 0x200000;
constexpr uint32 PLAYER_ROM_DIRECTORY = 0x30000;

// The file is a player ROM: its size and the directory
bool PlayerROM_IsImage(const char* path);
// Reads the ROM into memory (once per path)
bool PlayerROM_Load(const std::string& path);
bool PlayerROM_IsLoaded();
// A file of the loaded ROM by name, as stored; nullptr if there is none
const uint8* PlayerROM_File(const char* name, uint32& size);
// Flash address ($F0000000 up) of a byte of the loaded ROM
uint32 PlayerROM_Address(const uint8* p);

// Loads the player application from the ROM at path into the MPE and sets its entry point. The
// flash at $F0000000 shows the ROM while the player runs (the player reads ui.dat from there).
bool PlayerROM_Boot(MPE& mpe, const char* path);
// The player application is running
bool PlayerROM_IsPlayerRunning();
// The disc in the player: a DVD image, or none ("")
void PlayerROM_SetDisc(const std::string& image);
const std::string& PlayerROM_Disc();
// A file of the disc in the player by its path on the disc ("NUON/nuon.dat"), read whole;
// false if there is no such file
bool PlayerROM_ReadDiscFile(const char* path, std::vector<uint8>& data);
// The BIOS call LoadGame(path): the player starts the program of a NUON disc
void PlayerROM_LoadGame(MPE& mpe);
// Back to game mode (emulator reset or another program loaded)
void PlayerROM_Reset();

#endif
