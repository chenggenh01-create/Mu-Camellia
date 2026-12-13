// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef CAMELLIA_JUMP_FRAMEBUFFER_H
#define CAMELLIA_JUMP_FRAMEBUFFER_H
#include <Base.h>

#define CAMELLIA_FB_MAX_RUNS 100U
typedef struct {
  UINT64 Magic;
  UINT64 Base;
  UINT32 Width;
  UINT32 Height;
  UINT32 Pitch;
  UINT32 Depth;
} CAMELLIA_FB_INFO;
typedef struct {
  UINT64 Address;
  UINT32 Pages;
  UINT32 Reserved;
} CAMELLIA_FB_RUN;
typedef struct {
  UINT64 Magic;
  UINT64 Size;
  UINT32 PageSize;
  UINT32 RunCount;
  CAMELLIA_FB_RUN Run[CAMELLIA_FB_MAX_RUNS];
} CAMELLIA_FB_MAP;

STATIC
BOOLEAN
JumpFramebufferValid (VOID)
{
  CONST volatile CAMELLIA_FB_INFO *Info;
  CONST volatile CAMELLIA_FB_MAP  *Map;
  UINT64 Total;
  UINT64 Length;
  UINT64 Address;
  UINT64 OtherLength;
  UINTN Index;
  UINTN Other;

  Info = (CONST volatile CAMELLIA_FB_INFO *)(UINTN)0xA4000000ULL;
  Map = (CONST volatile CAMELLIA_FB_MAP *)(UINTN)0xA4000100ULL;
  if ((Info->Magic != 0x3130424649464555ULL) ||
      (Map->Magic != 0x314D504649465545ULL) ||
      (Info->Depth != 32) || (Info->Width < 320) || (Info->Width > 4096) ||
      (Info->Height < 240) || (Info->Height > 4096) ||
      (Info->Pitch < (UINT64)Info->Width * 4) || (Info->Pitch > 32768) ||
      ((Info->Pitch & 3) != 0) || (Map->PageSize != 4096) ||
      (Map->RunCount == 0) || (Map->RunCount > CAMELLIA_FB_MAX_RUNS) ||
      (Map->Size > 64ULL * 1024 * 1024) ||
      ((UINT64)Info->Pitch * Info->Height > Map->Size))
  {
    return FALSE;
  }

  Total = 0;
  for (Index = 0; Index < Map->RunCount; Index++) {
    Address = Map->Run[Index].Address;
    Length = (UINT64)Map->Run[Index].Pages * 4096;
    if ((Length == 0) || (Address < 0x40000000ULL) ||
        (Address >= 0x200000000ULL) || ((Address & 4095) != 0) ||
        (Length > 0x200000000ULL - Address) ||
        ((Address < 0x44000000ULL) && (Address + Length > 0x40280000ULL)) ||
        ((Address < 0x9C000000ULL) && (Address + Length > 0x98000000ULL)) ||
        ((Address < 0xA0240000ULL) && (Address + Length > 0xA0000000ULL)) ||
        ((Address < 0xA4001000ULL) && (Address + Length > 0xA4000000ULL)))
    {
      return FALSE;
    }

    for (Other = 0; Other < Index; Other++) {
      OtherLength = (UINT64)Map->Run[Other].Pages * 4096;
      if ((Address < Map->Run[Other].Address + OtherLength) &&
          (Map->Run[Other].Address < Address + Length))
      {
        return FALSE;
      }
    }

    Total += Length;
    if (Total > 64ULL * 1024 * 1024) {
      return FALSE;
    }
  }

  return Total >= Map->Size;
}
#endif
