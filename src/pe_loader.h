#ifndef PE_LOADER_H
#define PE_LOADER_H

#include "basetypes.h"
#include <string>

class MPE;

// Presentation engine (PE) from a player firmware image.
//
// Programs that play DVD video clips (libmovie _PlayClip) call LoadPE and SecureForPE, then the
// PE API at $80008000 (EnterPE, PresentVOB, IsPresenting, ...), and BiosResume when they are done.
// If [PresentationEngine] in nuance.cfg names an unpacked PE COFF image, LoadPE loads it and the
// API calls go to the PE itself; otherwise LoadPE does nothing and the built-in PE stubs answer.
// The PE reaches the player hardware through the HAL jump table at $80006000, which is routed to
// handlers here.

// BIOS LoadPE
void PE_Load(MPE &mpe);
// Called by BiosResume: restore the state saved by PE_Load
void PE_Unload();
// Emulator reset or reload: drop the PE without returning to the program (the tables it
// replaced are restored, its timers, interrupts and display stop)
void PE_Reset();
bool PE_IsLoaded();

// HAL jump table entries jump to ROM_HAL_BASE + 8 * index
#define ROM_HAL_BASE (0xF0010000U)
#define HAL_ENTRIES (256U)
inline bool PE_IsHalAddress(const uint32 address) { return (address >= ROM_HAL_BASE) && (address < ROM_HAL_BASE + (HAL_ENTRIES << 3)); }
void PE_CallHal(MPE &mpe, const uint32 address);
// HAL jump table entries to the HAL support (the drive), at boot
void PE_InitHALJumpTable();

// Communication bus packet from an MPE to the miscellaneous IO interface ($45), the DMA
// controller ($47) or the CDI ($4A) while the PE is loaded. Returns false if the packet is not handled here.
bool PE_CommDevice(const uint32 source, const uint32 target, const uint32 packet[4]);

// Called by TriggerScheduledInterrupts while the PE is loaded.
// System timer 0: the PE programs it for a 90 kHz clock (its system time clock). This raises one
// timer 0 interrupt per elapsed timer period (host time) instead of the main loop's timer 0, each
// as soon as the previous one has been taken.
// Disc data: while the PE has the drive reading, sectors go to the Coded Data Interface (CDI)
// destination MPE as communication bus packets, at a limited rate, whenever its receive buffer
// is free.
void PE_Pump();
// Before a frame is drawn (the MPEs stopped): the main channel shows the frame the PE displays now.
// Once per field is not enough: MPE2 decodes into the frame displayed before, so a frame drawn
// after the PE moved on but before the next field's update would show a picture being decoded.
void PE_RefreshDisplay();

// MediaIoctl(GET_PHYSICAL), which returns sector 0: the drive reads this file from sector 0 on
void PE_SetDiscFile(const std::string& file);
// Disc sector (DVD physical sector number) of a clip file's first sector, as MEDIA_IOCTL_GET_PHYSICAL
// reports it. DVD data starts at $30000, files follow the file system. The PE works in these
// numbers, and at the end of a clip it may seek to $30000 plus a sector number of the next clip's
// own navigation data (relative to that clip): on a disc that lands before the file, where there
// is no video, and the presentation ends. With the file at sector 0 it would land in another clip.
constexpr uint32 PE_DISC_FILE_SECTOR = 0x30400;
// A whole DVD image: its sector 0 is disc sector $30000, the start of the data area, and the
// drive reads the control data zone of the lead-in as a pressed DVD-ROM has it
void PE_SetDiscImage(const std::string& file);

#endif
