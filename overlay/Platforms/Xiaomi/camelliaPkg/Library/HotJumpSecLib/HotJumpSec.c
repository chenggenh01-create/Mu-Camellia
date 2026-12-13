// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Base.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/PlatformSecLib.h>
#include <Library/PrintLib.h>
#include <Library/SerialPortLib.h>
#include "../../Include/JumpLiveStatus.h"

#define TOPRGU_WDT_MODE      0x10007000U
#define TOPRGU_WDT_MODE_KEY  0x22000000U
#define TOPRGU_WDT_ENABLE    BIT0

#define FB_INFO_ADDRESS  0xA4000000ULL
#define FB_MAP_ADDRESS   0xA4000100ULL
#define FB_INFO_MAGIC    0x3130424649464555ULL
#define FB_MAP_MAGIC     0x314D504649465545ULL
#define MAX_FB_RUNS      100U

typedef struct {
  UINT64  Magic;
  UINT64  Base;
  UINT32  Width;
  UINT32  Height;
  UINT32  Pitch;
  UINT32  Depth;
} JUMP_FB_INFO;

typedef struct {
  UINT64  Address;
  UINT32  Pages;
  UINT32  Reserved;
} JUMP_FB_RUN;

typedef struct {
  UINT64       Magic;
  UINT64       Size;
  UINT32       PageSize;
  UINT32       RunCount;
  JUMP_FB_RUN  Run[MAX_FB_RUNS];
} JUMP_FB_MAP;

STATIC_ASSERT (OFFSET_OF (JUMP_FB_MAP, Run) == 24, "Unexpected jump2 framebuffer map layout");

STATIC
VOID
PaintRows (
  IN UINT32   Marker,
  IN BOOLEAN  WholeRun,
  IN UINT32   FaultBits,
  IN BOOLEAN  ShowFault
  )
{
  CONST JUMP_FB_INFO  *Info;
  CONST JUMP_FB_MAP   *Map;
  UINT64              BytesLeft;
  UINT64              Address;
  UINT64              Length;
  UINT32              Index;
  UINT32              Pixel;
  UINT32              Column;
  UINT32              Cell;
  EFI_MEMORY_REGION_DESCRIPTOR Region;

  if (WholeRun) {
    if (!EFI_ERROR (LocateMemoryRegionByName ("Jump Progress", &Region))) {
      for (UINTN Offset = 0; Offset < Region.Length; Offset += sizeof (UINT32)) {
        *(volatile UINT32 *)(UINTN)(Region.Address + Offset) = Marker;
      }

      MemoryFence ();
    }

    return;
  }

  // Initial SEC marker. At this point the MMU and data cache are off.
  Info = (CONST JUMP_FB_INFO *)(UINTN)FB_INFO_ADDRESS;
  Map  = (CONST JUMP_FB_MAP *)(UINTN)FB_MAP_ADDRESS;
  if ((Info->Magic != FB_INFO_MAGIC) || (Info->Depth != 32) ||
      (Info->Pitch < 4) || (Info->Pitch > 16384) || ((Info->Pitch & 3) != 0) ||
      (Info->Height < 12) || (Map->Magic != FB_MAP_MAGIC) ||
      (Map->PageSize != 4096) || (Map->RunCount == 0) ||
      (Map->RunCount > MAX_FB_RUNS))
  {
    return;
  }

  if (ShowFault && (Info->Pitch < 64 * sizeof (UINT32))) {
    return;
  }

  BytesLeft = (UINT64)Info->Pitch * 12;
  if (BytesLeft > Map->Size) {
    return;
  }

  UINT64 RowBytes = 0;
  for (Index = 0; (Index < Map->RunCount) && (BytesLeft != 0); Index++) {
    Address = Map->Run[Index].Address;
    Length  = MIN (BytesLeft, (UINT64)Map->Run[Index].Pages * Map->PageSize);
    if ((Address < 0x40000000ULL) || (Address >= 0x200000000ULL) ||
        ((Address & 4095) != 0) || (Length > (0x200000000ULL - Address)))
    {
      return;
    }

    for (UINT64 Offset = 0; Offset < Length; Offset += sizeof (UINT32)) {
      Pixel = Marker;
      if (ShowFault) {
        Column = (UINT32)(((RowBytes + Offset) % Info->Pitch) / sizeof (UINT32));
        Cell   = Column * 34 / (Info->Pitch / sizeof (UINT32));
        if ((Cell > 0) && (Cell < 33)) {
          Pixel = ((FaultBits & (1U << (32 - Cell))) != 0) ? 0x00FFFFFFU : 0x00000000U;
        }
      }

      *(volatile UINT32 *)(UINTN)(Address + Offset) = Pixel;
    }

    RowBytes  += Length;
    BytesLeft -= Length;
  }

  MemoryFence ();
}

// Physical framebuffer diagnostics used only while the SEC data cache/MMU are off.
STATIC CONST UINT8 mDiagFont[36][7] = {
  {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14},
  {14,17,1,2,4,8,31}, {30,1,1,14,1,1,30},
  {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
  {6,8,16,30,17,17,14}, {31,1,2,4,8,8,8},
  {14,17,17,14,17,17,14}, {14,17,17,15,1,2,12},
  {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30},
  {14,17,16,16,16,17,14}, {30,17,17,17,17,17,30},
  {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
  {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17},
  {14,4,4,4,4,4,14}, {7,2,2,2,18,18,12},
  {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
  {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17},
  {14,17,17,17,17,17,14}, {30,17,17,30,16,16,16},
  {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
  {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4},
  {17,17,17,17,17,17,14}, {17,17,17,17,17,10,4},
  {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
  {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31}
};

STATIC
UINT8
DiagGlyph (
  IN CHAR8  Character,
  IN UINTN  Row
  )
{
  if ((Character >= 'a') && (Character <= 'z')) {
    Character -= 'a' - 'A';
  }

  if ((Character >= '0') && (Character <= '9')) {
    return mDiagFont[Character - '0'][Row];
  }

  if ((Character >= 'A') && (Character <= 'Z')) {
    return mDiagFont[10 + Character - 'A'][Row];
  }

  return 0;
}

STATIC
VOID
DiagLine (
  IN UINT32       Y,
  IN CONST CHAR8  *Text,
  IN UINT32       Foreground
  )
{
  CONST JUMP_FB_INFO  *Info;
  CONST JUMP_FB_MAP   *Map;
  UINTN               TextLength;
  UINT32              Width;
  UINT32              Row;
  UINT32              Run;
  UINT32              Column;
  UINT64              Offset;
  UINT64              RunBytes;
  UINT64              Count;
  UINT64              WriteStart;
  UINT64              WriteEnd;
  UINTN               Index;
  UINTN               Character;
  UINTN               GlyphColumn;
  volatile UINT32     *Pixels;
  UINT32              Color;

  Info = (CONST JUMP_FB_INFO *)(UINTN)FB_INFO_ADDRESS;
  Map  = (CONST JUMP_FB_MAP *)(UINTN)FB_MAP_ADDRESS;
  if ((Info->Magic != FB_INFO_MAGIC) || (Info->Depth != 32) ||
      (Info->Width < 320) || (Info->Width > 2048) ||
      (Info->Pitch < (UINT64)Info->Width * 4) || (Info->Pitch > 16384) ||
      ((Info->Pitch & 3) != 0) || ((UINT64)Y + 28 > Info->Height) ||
      (Map->Magic != FB_MAP_MAGIC) || (Map->PageSize != 4096) ||
      (Map->RunCount == 0) || (Map->RunCount > MAX_FB_RUNS) ||
      (((UINT64)Y + 28) * Info->Pitch > Map->Size))
  {
    return;
  }

  Width      = Info->Width;
  TextLength = AsciiStrLen (Text);
  for (Row = 0; Row < 28; Row++) {
    Offset = (UINT64)(Y + Row) * Info->Pitch;
    Column = 0;
    for (Run = 0; (Run < Map->RunCount) && (Column < Width); Run++) {
      RunBytes = (UINT64)Map->Run[Run].Pages * Map->PageSize;
      if (Offset >= RunBytes) {
        Offset -= RunBytes;
        continue;
      }

      if ((Map->Run[Run].Address < 0x40000000ULL) ||
          (Map->Run[Run].Address >= 0x200000000ULL) ||
          ((Map->Run[Run].Address & 4095) != 0) ||
          (RunBytes > 0x200000000ULL - Map->Run[Run].Address))
      {
        return;
      }

      Count  = MIN ((UINT64)(Width - Column), (RunBytes - Offset) / 4);
      WriteStart = Map->Run[Run].Address + Offset;
      WriteEnd   = WriteStart + Count * sizeof (UINT32);
      // The diagnostic renderer must never overwrite active UEFI memory.
      if (((WriteStart < 0x44000000ULL) && (WriteEnd > 0x40280000ULL)) ||
          ((WriteStart < 0xA0240000ULL) && (WriteEnd > 0xA0000000ULL)) ||
          ((WriteStart < 0xA4001000ULL) && (WriteEnd > 0xA4000000ULL)))
      {
        return;
      }

      Pixels = (volatile UINT32 *)(UINTN)(Map->Run[Run].Address + Offset);
      for (Index = 0; Index < Count; Index++, Column++) {
        Character   = Column / 18;
        GlyphColumn = (Column % 18) / 3;
        Color       = 0x00101010U;
        if ((Row < 21) && (Character < TextLength) && (GlyphColumn < 5) &&
            ((DiagGlyph (Text[Character], Row / 3) & (1U << (4 - GlyphColumn))) != 0))
        {
          Color = Foreground;
        }

        Pixels[Index] = Color;
      }

      Offset = 0;
    }
  }

  MemoryFence ();
}

STATIC
VOID
DiagValue (
  IN UINT32       Y,
  IN CONST CHAR8  *Label,
  IN UINT64       Value
  )
{
  CHAR8 Text[48];

  AsciiSPrint (Text, sizeof (Text), "%a %016lx", Label, Value);
  DiagLine (Y, Text, 0x00FFFFFFU);
}

STATIC
UINT64
DiagPageWalk (
  IN UINT64   Ttbr,
  IN UINT64   Tcr,
  IN UINTN    Address,
  OUT UINT64  Descriptors[4]
  )
{
  UINT64        TableAddress;
  CONST UINT64  *Table;
  UINT64        Entry;
  UINTN         Level;
  UINTN         T0sz;
  UINTN         Shift;

  for (Level = 0; Level < 4; Level++) {
    Descriptors[Level] = 0;
  }

  T0sz = Tcr & 63;
  if ((T0sz < 16) || (T0sz > 39)) {
    return 0;
  }

  TableAddress = Ttbr & 0x0000FFFFFFFFF000ULL;
  for (Level = (T0sz - 16) / 9; Level < 4; Level++) {
    // All bootstrap translation tables are allocated in the current DXE heap.
    if ((TableAddress < 0x40280000ULL) || (TableAddress > 0x43FFF000ULL)) {
      return 0;
    }

    Table = (CONST UINT64 *)(UINTN)TableAddress;
    Shift = 12 + (3 - Level) * 9;
    Entry = Table[(Address >> Shift) & 511];
    Descriptors[Level] = Entry;
    if (((Entry & 3) == 0) || ((Entry & 3) == 2)) {
      return 0;
    }

    if ((Level == 3) || ((Entry & 3) == 1)) {
      return Entry;
    }

    TableAddress = Entry & 0x0000FFFFFFFFF000ULL;
  }

  return 0;
}

VOID
CamelliaEnableMmuAndMark (
  IN volatile UINT32  *Pixels
  );

extern UINT8 SecVectorTable[];

STATIC
VOID
DiagMmuState (
  IN UINTN  FramebufferPage
  )
{
  UINT64 El;
  UINT64 Sctlr;
  UINT64 Tcr;
  UINT64 Ttbr;
  UINT64 Mair;
  UINT64 Vbar;
  UINT64 Mmfr;
  UINT64 Stack;
  UINT64 Hcr;
  UINT64 Code[4];
  UINT64 Other[4];
  UINT64 VectorLeaf;
  UINT64 StackLeaf;

  __asm__ __volatile__ ("mrs %0, CurrentEL" : "=r" (El));
  __asm__ __volatile__ ("mrs %0, ID_AA64MMFR0_EL1" : "=r" (Mmfr));
  __asm__ __volatile__ ("mov %0, sp" : "=r" (Stack));
  Hcr = 0;
  if (El == 8) {
    __asm__ __volatile__ ("mrs %0, SCTLR_EL2" : "=r" (Sctlr));
    __asm__ __volatile__ ("mrs %0, TCR_EL2" : "=r" (Tcr));
    __asm__ __volatile__ ("mrs %0, TTBR0_EL2" : "=r" (Ttbr));
    __asm__ __volatile__ ("mrs %0, MAIR_EL2" : "=r" (Mair));
    __asm__ __volatile__ ("mrs %0, VBAR_EL2" : "=r" (Vbar));
    __asm__ __volatile__ ("mrs %0, HCR_EL2" : "=r" (Hcr));
  } else {
    __asm__ __volatile__ ("mrs %0, SCTLR_EL1" : "=r" (Sctlr));
    __asm__ __volatile__ ("mrs %0, TCR_EL1" : "=r" (Tcr));
    __asm__ __volatile__ ("mrs %0, TTBR0_EL1" : "=r" (Ttbr));
    __asm__ __volatile__ ("mrs %0, MAIR_EL1" : "=r" (Mair));
    __asm__ __volatile__ ("mrs %0, VBAR_EL1" : "=r" (Vbar));
  }

  DiagLine (32, "MMU DATA PROBES READY", 0x0000FFFFU);
  DiagLine (208, "MMU REGISTER READBACK", 0x0000FF00U);
  DiagValue (236, "EL", El);
  DiagValue (264, "SCTLR", Sctlr);
  DiagValue (292, "TCR", Tcr);
  DiagValue (320, "TTBR0", Ttbr);
  DiagValue (348, "MAIR", Mair);
  DiagValue (376, "VBAR", Vbar);
  DiagValue (404, "MMFR0", Mmfr);
  DiagValue (432, "PC", (UINTN)CamelliaEnableMmuAndMark);
  DiagValue (460, "SP", Stack);
  DiagPageWalk (Ttbr, Tcr, (UINTN)CamelliaEnableMmuAndMark, Code);
  VectorLeaf = DiagPageWalk (Ttbr, Tcr, (UINTN)SecVectorTable, Other);
  StackLeaf  = DiagPageWalk (Ttbr, Tcr, Stack, Other);
  DiagValue (488, "CODE L0", Code[0]);
  DiagValue (516, "CODE L1", Code[1]);
  DiagValue (544, "CODE L2", Code[2]);
  DiagValue (572, "CODE L3", Code[3]);
  DiagValue (600, "VEC LEAF", VectorLeaf);
  DiagValue (628, "STK LEAF", StackLeaf);
  DiagValue (656, "FB PAGE", FramebufferPage);
  DiagValue (684, "FB LEAF", DiagPageWalk (Ttbr, Tcr, FramebufferPage, Other));
  DiagValue (744, "FB PAGES", ((CONST JUMP_FB_MAP *)(UINTN)FB_MAP_ADDRESS)->Run[0].Pages);
  if (El == 8) {
    DiagValue (712, "HCR", Hcr);
  }
}


VOID
CamelliaSecStage (
  IN UINT32       Stage,
  IN CONST CHAR8  *Label
  )
{
  JumpLiveStage (Stage, Label);
}

VOID
PlatformInitialize (
  VOID
  )
{
  UINT32  Mode;
  UINT32  Marker;

  // Stop the inherited TOPRGU watchdog before accessing the framebuffer.
  // Preserve the mode configuration, following the Linux stop operation.
  Mode = MmioRead32 (TOPRGU_WDT_MODE);
  MmioWrite32 (TOPRGU_WDT_MODE, (Mode & ~TOPRGU_WDT_ENABLE) | TOPRGU_WDT_MODE_KEY);
  Mode   = MmioRead32 (TOPRGU_WDT_MODE);
  Marker = ((Mode & TOPRGU_WDT_ENABLE) == 0) ? 0x0000FF00U : 0x00FF0000U;

  PaintRows (Marker, FALSE, 0, FALSE);
}

VOID
CamelliaSecProgress (
  IN UINT32   Color,
  IN BOOLEAN  MmuEnabled
  )
{
  PaintRows (Color, MmuEnabled, 0, FALSE);
}

VOID
CamelliaSecException (
  IN UINT32  Type,
  IN UINTN   Elr,
  IN UINTN   Esr,
  IN UINTN   Far
  )
{
  CHAR8  Message[112];
  UINTN  Length;

  // The SEC vector and handler are identity mapped. Restore physical
  // accesses before touching the Linux scanout pages on a terminal fault.
  ArmDisableCachesAndMmu ();
  PaintRows (0x00FF00FFU, FALSE, (UINT32)Esr, TRUE);
  DiagLine (32, "MMU EXCEPTION", 0x00FF00FFU);
  DiagValue (60, "TYPE", Type);
  DiagValue (88, "ELR", Elr);
  DiagValue (116, "ESR", Esr);
  DiagValue (144, "FAR", Far);
  Length = AsciiSPrint (
             Message,
             sizeof (Message),
             "SEC exception %u ELR=%lx ESR=%lx FAR=%lx\n",
             Type,
             (UINT64)Elr,
             (UINT64)Esr,
             (UINT64)Far
             );
  SerialPortWrite ((UINT8 *)Message, Length);
}

UINT64
CamelliaMmuAccessProbe (
  IN volatile VOID  *Address,
  IN UINT64         Value,
  IN UINTN          Width,
  IN UINTN          CacheEnabled
  );

STATIC
VOID
DiagProbeFailure (
  IN CONST CHAR8  *Stage,
  IN UINT64       Expected,
  IN UINT64       Observed
  )
{
  DiagLine (32, Stage, 0x00FF0000U);
  DiagValue (60, "EXPECTED", Expected);
  DiagValue (88, "OBSERVED", Observed);
  CpuDeadLoop ();
}

VOID
CamelliaRunMmuAccessProbes (
  IN volatile UINT32  *Pixels
  )
{
  volatile UINT64               Scratch;
  UINT64                        Pattern;
  UINT64                        Result;
  UINT64                        Expected;
  UINT32                        SavedPixel;
  UINTN                         Offset;
  EFI_MEMORY_REGION_DESCRIPTOR  Heap;

  if (Pixels == NULL) {
    DiagProbeFailure ("NO FB PAGE", 1, 0);
    return;
  }

  Scratch = 0;
  Pattern = 0x57AC29D31486B0EFULL;
  DiagLine (32, "MMU STACK TEST", 0x00FFFF00U);
  Result = CamelliaMmuAccessProbe (&Scratch, Pattern, 8, FALSE);
  if ((Result != Pattern) || (Scratch != Pattern)) {
    DiagProbeFailure ("MMU STACK FAILED", Pattern, Result);
    return;
  }

  DiagLine (32, "MMU STACK PASSED", 0x0000FF00U);
  SavedPixel = *Pixels;
  DiagLine (60, "MMU FB TEST", 0x00FFFF00U);
  Result = CamelliaMmuAccessProbe (Pixels, 0x00FFAA33U, 4, FALSE);
  *Pixels = SavedPixel;
  MemoryFence ();
  if (Result != 0x00FFAA33U) {
    DiagProbeFailure ("MMU FB FAILED", 0x00FFAA33U, Result);
    return;
  }

  DiagLine (60, "MMU FB PASSED", 0x0000FF00U);
  Pattern = 0x13579BDF2468ACE0ULL;
  DiagLine (88, "CACHE STACK TEST", 0x00FFFF00U);
  Result = CamelliaMmuAccessProbe (&Scratch, Pattern, 8, TRUE);
  if ((Result != Pattern) || (Scratch != Pattern)) {
    DiagProbeFailure ("CACHE STACK FAILED", Pattern, Result);
    return;
  }

  DiagLine (88, "CACHE STACK PASSED", 0x0000FF00U);
  if (EFI_ERROR (LocateMemoryRegionByName ("DXE Heap", &Heap)) || (Heap.Length < 512)) {
    DiagProbeFailure ("NO HEAP FOR TEST", 512, 0);
    return;
  }

  DiagLine (116, "CACHE HOB SAMPLE TEST", 0x00FFFF00U);
  for (Offset = 0; Offset < 512; Offset += 64) {
    Expected = *(volatile UINT64 *)(UINTN)(Heap.Address + Offset);
    Result = CamelliaMmuAccessProbe ((volatile VOID *)(UINTN)(Heap.Address + Offset), 0, 0, TRUE);
    if (Result != Expected) {
      DiagValue (144, "ADDRESS", Heap.Address + Offset);
      DiagProbeFailure ("CACHE HOB MISMATCH", Expected, Result);
      return;
    }
  }

  DiagLine (116, "CACHE HOB SAMPLE PASSED", 0x0000FF00U);
  DiagLine (144, "NEXT LIVE MMU AND CACHE", 0x00FFFF00U);
}

VOID *
CamelliaMmuMarkerPage (
  VOID
  )
{
  EFI_MEMORY_REGION_DESCRIPTOR  Region;

  if (EFI_ERROR (LocateMemoryRegionByName ("Jump Progress", &Region)) ||
      (Region.Length < EFI_PAGE_SIZE))
  {
    return NULL;
  }

  DiagMmuState ((UINTN)Region.Address);
  return (VOID *)(UINTN)Region.Address;
}
