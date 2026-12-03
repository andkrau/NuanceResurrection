#ifndef BDMA_TYPE6_H
#define BDMA_TYPE6_H

#include "dma.h"
#include "mpe.h"

//pixel type 6 (32 bit pixels with 32 bit Z), reads and writes in every direction
BilinearDMAHandlerProto BDMA_Type6;
//pixel type 7 (Z field only of type 6 data), writes in every direction
BilinearDMAHandlerProto BDMA_Type7;

#endif
