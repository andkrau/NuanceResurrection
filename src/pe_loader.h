#ifndef PE_LOADER_H
#define PE_LOADER_H

#include "basetypes.h"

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
bool PE_IsLoaded();

// HAL jump table entries jump to ROM_HAL_BASE + 8 * index
#define ROM_HAL_BASE (0xF0010000U)
#define HAL_ENTRIES (256U)
inline bool PE_IsHalAddress(const uint32 address) { return (address >= ROM_HAL_BASE) && (address < ROM_HAL_BASE + (HAL_ENTRIES << 3)); }
void PE_CallHal(MPE &mpe, const uint32 address);

// Communication bus packet from an MPE to the miscellaneous IO interface ($45) or the DMA
// controller ($47) while the PE is loaded. Returns false if the packet is not handled here.
bool PE_CommDevice(const uint32 source, const uint32 target, const uint32 packet[4]);

// The PE programs system timer 0 for a 90 kHz clock (its system time clock). While it does, this
// raises one timer 0 interrupt per elapsed timer period (host time) instead of the main loop's
// timer 0, each as soon as the previous one has been taken. Called by TriggerScheduledInterrupts.
void PE_Timer0Pump();

#endif
