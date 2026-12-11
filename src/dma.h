#ifndef dmaH
#define dmaH

#include "basetypes.h"

class MPE;

#define GetPixBaseAddr(base,offset,shift) ((base) + ((offset) << (shift)))

typedef void (* BilinearDMAHandler)(MPE &mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr);
typedef void BilinearDMAHandlerProto(MPE &mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr);

void DMALinear(MPE &mpe, const uint32 flags, const uint32 baseaddr, const uint32 intaddr);
void DMALinear(MPE &mpe);
//returns false if the command could not be carried out (a command error)
bool DMABiLinear(MPE &mpe, const uint32 flags, const uint32 baseaddr, const uint32 xinfo, const uint32 yinfo, const uint32 intaddr);
void DMABiLinear(MPE &mpe);
void DMAWait(MPE &mpe);
void DMADo(MPE &mpe);

//mdmactl error bits
#define MDMACTL_CMD_ERROR (1U << 15)
#define MDMACTL_DMPE_ERROR (1U << 14)

//Moves mdmacptr on to the next command of a batch. Returns false, and sets the command pointer error bit,
//if that would take the command pointer out of its 32K byte range: the batch then ends.
bool NextBatchDMACommand(MPE &mpe, const uint32 cmdSize);

#endif
