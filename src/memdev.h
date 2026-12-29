#ifndef memdevH
#define memdevH

class MPE;

// Memory device (memory card) functions of the BIOS, see memdev.h of the SDK. One card, kept in
// the file named by [MemoryCard] in nuance.cfg; without that setting no card is present.

void InitMemDev(); // loads the card (creates the file if there is none) and its device record

void GetMemDevice(MPE &mpe);
void WriteMemDevSector(MPE &mpe);
void ReadMemDev(MPE &mpe);

#endif
