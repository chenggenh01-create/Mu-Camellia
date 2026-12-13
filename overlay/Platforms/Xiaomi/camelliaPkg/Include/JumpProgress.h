// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef CAMELLIA_JUMP_PROGRESS_H
#define CAMELLIA_JUMP_PROGRESS_H

#include <Base.h>

#define JUMP_MAP_ADDRESS  0xA4000100ULL
#define JUMP_MAP_MAGIC    0x314D504649465545ULL
#define JUMP_PAGE_SIZE    4096U
#define JUMP_PROGRESS_MAX_PAGES  128U

STATIC
UINT64
GetJumpProgressPage (
  OUT UINTN *Bytes
  )
{
  CONST volatile UINT64  *Map;
  UINT64                 Page;

  *Bytes = 0;
  Map  = (CONST volatile UINT64 *)(UINTN)JUMP_MAP_ADDRESS;
  if ((Map[0] != JUMP_MAP_MAGIC) || (Map[1] < JUMP_PAGE_SIZE) ||
      ((UINT32)Map[2] != JUMP_PAGE_SIZE) || ((Map[2] >> 32) == 0) ||
      ((Map[2] >> 32) > 100) || ((UINT32)Map[4] == 0))
  {
    return 0;
  }

  Page = Map[3];
  if ((Page < 0x40000000ULL) || (Page >= 0x200000000ULL) ||
      ((Page & (JUMP_PAGE_SIZE - 1)) != 0))
  {
    return 0;
  }

  *Bytes = MIN (MIN ((UINTN)(UINT32)Map[4], JUMP_PROGRESS_MAX_PAGES) * JUMP_PAGE_SIZE,
                (UINTN)(Map[1] & ~(UINT64)(JUMP_PAGE_SIZE - 1)));
  if (*Bytes > 0x200000000ULL - Page) {
    *Bytes = 0;
    return 0;
  }

  return Page;
}
#endif
