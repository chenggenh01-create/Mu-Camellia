// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <AsmMacroLib.h>

ASM_FUNC (PlatformAssemblyInitialize)
  ret

// x0=address, x1=test value, x2=width (0=read-only 64, 4=32, 8=64), x3=cache.
// Enter/leave with M=C=0. Never use the stack in this function.
// A cacheable write is cleaned AND invalidated before restoring SCTLR;
// a read-only sample is only invalidated, never writing old cache data back.
ASM_FUNC (CamelliaMmuAccessProbe)
  mrs     x6, CurrentEL
  cmp     x6, #8
  b.eq    2f
  mrs     x4, sctlr_el1
  b       3f
2:
  mrs     x4, sctlr_el2
3:
  bic     x5, x4, #0x80000
  orr     x5, x5, #1
  cbz     x3, 4f
  orr     x5, x5, #4
4:
  dsb     sy
  cmp     x6, #8
  b.eq    5f
  tlbi    vmalle1
  dsb     sy
  isb
  msr     sctlr_el1, x5
  isb
  b       6f
5:
  tlbi    alle2
  dsb     sy
  isb
  msr     sctlr_el2, x5
  isb
6:
  cbz     x2, 8f
  cmp     x2, #4
  b.eq    7f
  str     x1, [x0]
  ldr     x7, [x0]
  b       9f
7:
  str     w1, [x0]
  ldr     w7, [x0]
  b       9f
8:
  ldr     x7, [x0]
9:
  dsb     sy
  cbz     x3, 11f
  cbz     x2, 10f
  dc      civac, x0
  b       11f
10:
  dc      ivac, x0
11:
  dsb     sy
  cmp     x6, #8
  b.eq    12f
  msr     sctlr_el1, x4
  isb
  b       13f
12:
  msr     sctlr_el2, x4
  isb
13:
  mov     x0, x7
  ret

// Resume the normal SEC path with M=1 and C=0 after the finite probes.
ASM_FUNC (CamelliaEnableMmuAndMark)
  mrs     x1, CurrentEL
  cmp     x1, #8
  b.eq    2f
  dsb     sy
  tlbi    vmalle1
  dsb     sy
  isb
  mrs     x2, sctlr_el1
  bic     x2, x2, #0x80000
  orr     x2, x2, #1
  msr     sctlr_el1, x2
  isb
  ret
2:
  dsb     sy
  tlbi    alle2
  dsb     sy
  isb
  mrs     x2, sctlr_el2
  bic     x2, x2, #0x80000
  orr     x2, x2, #1
  msr     sctlr_el2, x2
  isb
  ret
