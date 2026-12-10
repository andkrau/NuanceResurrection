#include "basetypes.h"
#include <io.h>
#include <sys/stat.h>
#include <fcntl.h>
#ifdef _WIN32
#include <share.h> // _SH_DENYWR
#endif
#include <cstring>
#include <cstdio>
#include "byteswap.h"
#include "nuonrom.h"
#include "player_rom.h"

bool MPE::LoadNuonRomFile(const char * const filename)
{
  char linebuf[64];
  int bytesRead;
  uint32 offset;

  //a DVD player's firmware ROM: start the player application
  PlayerROM_Reset();
  if(PlayerROM_IsImage(filename))
    return PlayerROM_Boot(*this, filename);

  int handle;
  if(_sopen_s(&handle,filename,O_RDONLY|O_BINARY,_SH_DENYWR,_S_IREAD) == 0 && handle >= 0)
  {
check_for_bles:
    bytesRead = _read(handle, linebuf, 16);
    if(bytesRead == 16)
    {
      if(strncmp(linebuf,"Bles",4) == 0)
      {
        const long where = _tell(handle) - 16;
        //This is a BLES file, not a NUONROM-DISK file.
        if((linebuf[4] == 0) && linebuf[5] == 1)
        {
          //Version 1?  COFF offset value is at offset 0x52
          bytesRead = _lseek(handle, 0x52 - 0x10, SEEK_CUR);
          
          _read(handle, linebuf, 2);
          union {
            uint32 u32;
            struct { uint8 u8[4]; };
          } intbuf;
          intbuf.u32 = 0;
          intbuf.u8[0] = linebuf[1];
          intbuf.u8[1] = linebuf[0];
          offset = intbuf.u32;
          _lseek(handle,where,SEEK_SET);
          goto load_coff_file;
        }
      }
      if(strncmp(linebuf,"NUONROM-DISK",12) == 0)
      {
        //skip to line containing "cd_app.cof"
        bytesRead = _read(handle, linebuf, 48);
        if(bytesRead == 48)
        {
          bytesRead = _read(handle, linebuf, 16);
          if(bytesRead == 16)
          {
            if(strncmp(linebuf,"cd_app.cof",10) == 0)
            {
              bytesRead = _read(handle, &offset, 4);
              SwapScalarBytes(&offset);
              uint32 length;
              bytesRead = _read(handle, &length, 4);
              SwapScalarBytes(&length);
              bytesRead = _read(handle, linebuf, 8);
              _lseek(handle, 0, SEEK_SET);

              if(bytesRead == 8)
              {
                //seek to the file offset point
load_coff_file:
                bytesRead = _lseek(handle, offset, SEEK_CUR);
                if(bytesRead != -1)
                {
                  return LoadCoffFile(filename,true,handle);
                }
                else
                {
                  goto failure;
                }
              }
            }
            else if(strncmp(linebuf,"nuon.run",8) == 0)
            {
              bytesRead = _read(handle, &offset, 4);
              SwapScalarBytes(&offset);
              uint32 length;
              bytesRead = _read(handle, &length, 4);
              SwapScalarBytes(&length);
              bytesRead = _read(handle, linebuf, 8);
              if(bytesRead == 8)
              {
                bytesRead = _lseek(handle, offset, SEEK_SET);
                if(bytesRead != -1)
                {
                  goto check_for_bles;
                }
                else
                {
                  goto failure;
                }
              }
              else
              {
                goto failure;
              }
            }
            else
            {
              goto failure;
            }
          }
          else
          {
            goto failure;
          }
        }
        else
        {
          goto failure;
        }
      }
      else
      {
        goto failure;
      }
    }
    else
    {
      goto failure;
    }
  }

failure:
  if (handle >= 0)
    _close(handle);

  return false;
}
