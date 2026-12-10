#include <io.h>
#include <fcntl.h>
#ifdef _WIN32
#include <share.h>    // _SH_DENYWR
#include <sys/stat.h> // _S_IREAD
#endif
#include <cstring>
#include "mpe.h"
#include "coff.h"
#include "NuonEnvironment.h"
#include "NuonMemoryMap.h"
#include "miniz.h"

extern NuonEnvironment nuonEnv;

#ifdef _MSC_VER
#define bswap32(n) _byteswap_ulong(n)
#define bswap16(n) _byteswap_ushort(n)
#else
#define bswap32(n) __builtin_bswap32(n)
#define bswap16(n) __builtin_bswap16(n)
#endif

struct FILHDR
{
  uint16 f_magic;         /* magic number             */
  uint16 f_nscns;         /* number of sections       */
  uint32 f_timdat;        /* time & date stamp        */
  uint32 f_symptr;        /* file pointer to symtab   */
  uint32 f_nsyms;         /* number of symtab entries */
  uint16 f_opthdr;        /* sizeof(optional hdr)     */
  uint16 f_flags;         /* flags                    */
};

struct SCNHDR
{
  char    s_name[8];  /* section name                     */
  uint32  s_paddr;    /* physical address, aliased s_nlib */
  uint32  s_vaddr;    /* virtual address                  */
  uint32  s_size;     /* section size                     */
  uint32  s_scnptr;   /* file ptr to raw data for section */
  uint32  s_relptr;   /* file ptr to relocation           */
  uint32  s_lnnoptr;  /* file ptr to line numbers         */
  uint32  s_nreloc;   /* number of relocation entries     */
  uint32  s_nlnno;    /* number of line number entries    */
  uint32  s_flags;    /* flags                            */
};

bool MPE::LoadCoffFile(const char * const filename, bool bSetEntryPoint, int handle)
{
  if(handle == -1)
  {
    if(_sopen_s(&handle, filename, O_RDONLY | O_BINARY, _SH_DENYWR, _S_IREAD) != 0 || handle == -1)
        return false;
  }

  if(handle >= 0)
  {
    const int start_offset = _tell(handle);

    FILHDR coffhdr;
    _read(handle, &coffhdr, sizeof(FILHDR));
    coffhdr.f_magic = bswap16(coffhdr.f_magic);
    coffhdr.f_nscns = bswap16(coffhdr.f_nscns);
    coffhdr.f_timdat = bswap32(coffhdr.f_timdat);
    coffhdr.f_symptr = bswap32(coffhdr.f_symptr);
    coffhdr.f_nsyms = bswap32(coffhdr.f_nsyms);
    coffhdr.f_opthdr = bswap16(coffhdr.f_opthdr);
    coffhdr.f_flags = bswap16(coffhdr.f_flags);

    //expect magic number 0x01 0x20
    if(coffhdr.f_magic != 0x0120)
      return false;

    //read the entry point, which is the first four bytes of the optional header
    uint32 entryPoint;
    _read(handle, &entryPoint, 4);
    entryPoint = bswap32(entryPoint);
    //skip past the remainder of the optional header
    _lseek(handle, (coffhdr.f_opthdr - 4), SEEK_CUR);
    while(coffhdr.f_nscns > 0)
    {
      SCNHDR sectionhdr;
      _read(handle, &sectionhdr, sizeof(SCNHDR));
      sectionhdr.s_paddr = bswap32(sectionhdr.s_paddr);
      sectionhdr.s_vaddr = bswap32(sectionhdr.s_vaddr);
      sectionhdr.s_size = bswap32(sectionhdr.s_size);
      sectionhdr.s_scnptr = bswap32(sectionhdr.s_scnptr);
      sectionhdr.s_relptr = bswap32(sectionhdr.s_relptr);
      sectionhdr.s_lnnoptr = bswap32(sectionhdr.s_lnnoptr);
      sectionhdr.s_nreloc = bswap32(sectionhdr.s_nreloc);
      sectionhdr.s_nlnno = bswap32(sectionhdr.s_nlnno);
      sectionhdr.s_flags = bswap32(sectionhdr.s_flags);

      if((sectionhdr.s_flags & 0x000000282) != 0)
      {
        //Don't skip the bss or section even though
        //it is marked as do-not-load.  VM Labs actually
        //puts code into the BSS section and later zeroes it
        //out after executing it.

        //if(strcmp(sectionhdr.s_name,"bss"))
        //{
          //Skip this section
          coffhdr.f_nscns--;
          continue;
        //}
      }

      //save position so we can go to the section data
      const long nextPos = _tell(handle);
      //start_offset may not be 0 if loading a COFF image stored inside of
      //a NUONROM-DISK image
      _lseek(handle,start_offset,SEEK_SET);
      _lseek(handle,sectionhdr.s_scnptr,SEEK_CUR);

      if(sectionhdr.s_paddr < MAIN_BUS_BASE)
      {
        //assume local MPE memory
        _read(handle,&dtrom[sectionhdr.s_paddr & MPE_VALID_MEMORY_MASK],sectionhdr.s_size);
      }
      else if(sectionhdr.s_paddr < SYSTEM_BUS_BASE)
      {
        //main bus DRAM
        if(strcmp(sectionhdr.s_name,"PATCH") == 0)
        {
          //zero out the first 16 bytes in the PATCH section to avoid
          //BIOS patching in the C startup code

          for(int i = 0; i < 16; i++)
            nuonEnv.mainBusDRAM[(sectionhdr.s_paddr & MAIN_BUS_VALID_MEMORY_MASK) + i] = 0;

          _lseek(handle,16,SEEK_CUR);
          _read(handle,&(nuonEnv.mainBusDRAM[(sectionhdr.s_paddr & MAIN_BUS_VALID_MEMORY_MASK) + 16]),sectionhdr.s_size - 16);
        }
        else
        {
          _read(handle,&(nuonEnv.mainBusDRAM[sectionhdr.s_paddr & MAIN_BUS_VALID_MEMORY_MASK]),sectionhdr.s_size);
        }
      }
      else
      {
        //assume system bus DRAM
        if(strcmp(sectionhdr.s_name,"PATCH") == 0)
        {
          //zero out the first 16 bytes in the PATCH section to avoid
          //BIOS patching in the C startup code

          for(int i = 0; i < 16; i++)
            nuonEnv.systemBusDRAM[(sectionhdr.s_paddr & SYSTEM_BUS_VALID_MEMORY_MASK) + i] = 0;

          _lseek(handle,16,SEEK_CUR);
          _read(handle,&(nuonEnv.systemBusDRAM[(sectionhdr.s_paddr & SYSTEM_BUS_VALID_MEMORY_MASK) + 16]),sectionhdr.s_size - 16);
        }
        else
        {
          _read(handle,&(nuonEnv.systemBusDRAM[(sectionhdr.s_paddr & SYSTEM_BUS_VALID_MEMORY_MASK)]),sectionhdr.s_size);
        }
      }

      coffhdr.f_nscns--;
      _lseek(handle,nextPos,SEEK_SET);
    }

    _close(handle);

    if(bSetEntryPoint)
    {
      pcexec = entryPoint;
    }

    return true;
  }
  else
  {
    return false;
  }
}

static inline uint32 ReadBE32(const uint8* const p) { return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | p[3]; }
static inline uint16 ReadBE16(const uint8* const p) { return (uint16)((p[0] << 8) | p[1]); }

// Loads a COFF image that is already in main bus or system bus DRAM (BIOS MemLoadCoff).
// Sections in local MPE memory go into this MPE, all others to their bus address.
// Returns the entry point, or 0 if the image can't be loaded (compressed zcoff images are not supported).
uint32 MPE::LoadCoffImage(const uint32 coffbase)
{
  const uint8* image;
  uint32 imageSize;
  if((coffbase >= MAIN_BUS_BASE) && (coffbase < SYSTEM_BUS_BASE))
  {
    image = nuonEnv.mainBusDRAM + (coffbase & MAIN_BUS_VALID_MEMORY_MASK);
    imageSize = MAIN_BUS_SIZE - (coffbase & MAIN_BUS_VALID_MEMORY_MASK);
  }
  else if(coffbase >= SYSTEM_BUS_BASE)
  {
    image = nuonEnv.systemBusDRAM + (coffbase & SYSTEM_BUS_VALID_MEMORY_MASK);
    imageSize = SYSTEM_BUS_SIZE - (coffbase & SYSTEM_BUS_VALID_MEMORY_MASK);
  }
  else
    return 0;

  return LoadCoffBuffer(image, imageSize);
}

// Section flag of a player firmware's COFF files: the section holds a raw deflate stream, and its
// size is the size of that stream
constexpr uint32 STYP_DEFLATED = 0x00010000;
// Section flag of uninitialised data
constexpr uint32 STYP_BSS = 0x00000080;

// Loads a COFF image from memory. Sections in local MPE memory go into this MPE, all others to
// their bus address. Deflated sections (STYP_DEFLATED) are inflated as the firmware's loader does.
// Sections named in skipSections (a list ending with nullptr) are left out; uninitialised data
// sections are cleared then.
// Returns the entry point, or 0 if the image can't be loaded.
uint32 MPE::LoadCoffBuffer(const uint8* const image, const uint32 imageSize, const char* const* const skipSections)
{
  if(imageSize < sizeof(FILHDR) + 4 || ReadBE16(image) != 0x0120)
    return 0;

  const uint32 nscns = ReadBE16(image + 2);
  const uint32 opthdr = ReadBE16(image + 16);
  const uint32 entryPoint = ReadBE32(image + sizeof(FILHDR));
  uint32 hdrOffset = sizeof(FILHDR) + opthdr;

  for(uint32 i = 0; i < nscns; i++, hdrOffset += sizeof(SCNHDR))
  {
    if(hdrOffset + sizeof(SCNHDR) > imageSize)
      return 0;

    const uint8* const sh = image + hdrOffset;
    const uint32 paddr = ReadBE32(sh + 8);
    uint32 size = ReadBE32(sh + 16);
    const uint32 scnptr = ReadBE32(sh + 20);
    const uint32 flags = ReadBE32(sh + 40);

    bool bSkip = false;
    for(const char* const* name = skipSections; name && *name && !bSkip; name++)
      bSkip = (strncmp((const char*)sh, *name, 8) == 0);
    if(bSkip)
      continue;

    if(skipSections && (flags & STYP_BSS) && size && (paddr >= SYSTEM_BUS_BASE) && (size <= SYSTEM_BUS_SIZE - (paddr & SYSTEM_BUS_VALID_MEMORY_MASK)))
    {
      memset(nuonEnv.systemBusDRAM + (paddr & SYSTEM_BUS_VALID_MEMORY_MASK), 0, size);
      continue;
    }

    //same rule as LoadCoffFile: skip sections that are not loaded
    if((flags & 0x000000282) != 0 || size == 0)
      continue;

    if(scnptr > imageSize || size > imageSize - scnptr)
      return 0;

    const uint8* src = image + scnptr;
    void* inflated = nullptr;
    if(flags & STYP_DEFLATED)
    {
      size_t inflatedSize = 0;
      inflated = tinfl_decompress_mem_to_heap(src, size, &inflatedSize, 0);
      if(!inflated)
        return 0;
      src = (const uint8*)inflated;
      size = (uint32)inflatedSize;
    }

    uint8* dest;
    uint32 avail;
    if(paddr < MAIN_BUS_BASE)
    {
      //local MPE memory
      dest = &dtrom[paddr & MPE_VALID_MEMORY_MASK];
      avail = MPE_LOCAL_MEMORY_SIZE - (paddr & MPE_VALID_MEMORY_MASK);
      UpdateInvalidateRegion(paddr & MPE_LOCAL_MEMORY_MASK, size);
    }
    else if(paddr < SYSTEM_BUS_BASE)
    {
      dest = nuonEnv.mainBusDRAM + (paddr & MAIN_BUS_VALID_MEMORY_MASK);
      avail = MAIN_BUS_SIZE - (paddr & MAIN_BUS_VALID_MEMORY_MASK);
    }
    else
    {
      dest = nuonEnv.systemBusDRAM + (paddr & SYSTEM_BUS_VALID_MEMORY_MASK);
      avail = SYSTEM_BUS_SIZE - (paddr & SYSTEM_BUS_VALID_MEMORY_MASK);
    }

    if(size > avail)
    {
      mz_free(inflated);
      return 0;
    }

    if((paddr >= MAIN_BUS_BASE) && (strncmp((const char*)sh, "PATCH", 8) == 0) && (size >= 16))
    {
      //as in LoadCoffFile: zero out the first 16 bytes of the PATCH section
      memset(dest, 0, 16);
      memmove(dest + 16, src + 16, size - 16);
    }
    else
      memmove(dest, src, size);
    mz_free(inflated);
  }

  //code in DRAM may have been replaced: make every MPE drop its cached instructions
  for(uint32 i = 0; i < 4; i++)
    nuonEnv.mpe[i].bInvalidateInstructionCaches = true;

  return entryPoint;
}
