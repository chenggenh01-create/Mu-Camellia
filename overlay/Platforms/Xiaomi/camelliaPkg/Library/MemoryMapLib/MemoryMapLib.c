#include <Library/MemoryMapLib.h>
#include "../../Include/JumpProgress.h"
#include "../../Include/JumpFramebuffer.h"
#include "../../Include/LoanPages.h"

STATIC
EFI_MEMORY_REGION_DESCRIPTOR
gMemoryDescriptor[14 + CAMELLIA_FB_MAX_RUNS + LOAN_RUNS] = {
  // Name, Address, Length, HobOption, ResourceType, ResourceAttribute, MemoryType, ArmAttribute

  // Use the jump2 FD and stack window. The DXE heap is shared with the preboot layout.
  {"UEFI Stack",         0xA0200000, 0x00040000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"UEFI FD",            0xA0000000, 0x00200000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"DXE Heap",           0x40280000, 0x03D80000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK},
  {"GIC Distributor",   0x0C000000, 0x00040000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"GIC Redistributors",0x0C040000, 0x00200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"TOPRGU",             0x10007000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"UART0",              0x11002000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Jump Handoff",        0xA4000000, 0x00001000, AddMem, MEM_RES,  UNCACHEABLE, Reserv, NS_UNCACHED_UNBUFFERED},
  {"TOPCKGEN",           0x10000000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"MUSB device",        0x11200000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"UFS HCI", 0x11270000, 0x3000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"UFS Reset", 0x10001000, 0x1000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"Jump Payload",       0x98000000, 0x04000000, AddMem, MEM_RES, UNCACHEABLE, Reserv, NS_UNCACHED_UNBUFFERED},
  {"Jump Progress",      0,          JUMP_PAGE_SIZE, AddMem, MEM_RES, UNCACHEABLE, Reserv, NS_UNCACHED_UNBUFFERED}
};

STATIC UINT8  mMemoryDescriptorCount;

STATIC VOID
AddLoanPages (VOID)
{
  CONST LoanTable *T = (CONST LoanTable *)(UINTN)(0xA01FF000U + LOAN_OFFSET);
  UINTN I, J;
  UINT64 Base, End;

  if (!LoanValid (T)) return;
  for (I = 0; I < T->Count; I++) {
    Base = (UINT64)T->Runs[I].First << 12;
    End = Base + ((UINT64)T->Runs[I].Count << 12);
    for (J = 0; J < mMemoryDescriptorCount; J++) {
      if (Base < gMemoryDescriptor[J].Address + gMemoryDescriptor[J].Length &&
          gMemoryDescriptor[J].Address < End) return;
    }
  }
  // Read every tag after Linux has stopped, before publishing any page.
  for (I = 0; I < T->Count; I++) {
    for (J = 0; J < T->Runs[I].Count; J++) {
      UINT64 Pfn = T->Runs[I].First + J;
      CONST volatile UINT64 *Ptr = (CONST volatile UINT64 *)(UINTN)(Pfn << 12);
      UINT64 Tag = LOAN_MAGIC ^ Pfn;
      if (Ptr[0] != Tag || Ptr[511] != ~Tag) return;
    }
  }
  for (I = 0; I < T->Count; I++) {
    gMemoryDescriptor[mMemoryDescriptorCount++] = (EFI_MEMORY_REGION_DESCRIPTOR){
      "Linux Loan", (UINT64)T->Runs[I].First << 12, (UINT64)T->Runs[I].Count << 12,
      AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK
    };
  }
}

VOID
GetMemoryMap (
  OUT EFI_MEMORY_REGION_DESCRIPTOR **MemoryDescriptor,
  OUT UINT8                         *MemoryDescriptorCount)
{
  EFI_MEMORY_REGION_DESCRIPTOR  *Progress;
  UINT64                         Page;
  UINTN                          Index;
  UINTN                          Bytes;
  UINT64                         RunAddress;
  UINT64                         RunLength;
  CONST CAMELLIA_FB_MAP          *Map;

  *MemoryDescriptor      = gMemoryDescriptor;
  if (mMemoryDescriptorCount != 0) {
    *MemoryDescriptorCount = mMemoryDescriptorCount;
    return;
  }

  mMemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor) - CAMELLIA_FB_MAX_RUNS - LOAN_RUNS - 1;
  *MemoryDescriptorCount = mMemoryDescriptorCount;
  Page = GetJumpProgressPage (&Bytes);
  if (Page == 0) {
    return;
  }

  for (Index = 0; Index < *MemoryDescriptorCount; Index++) {
    if ((Page < gMemoryDescriptor[Index].Address + gMemoryDescriptor[Index].Length) &&
        (gMemoryDescriptor[Index].Address < Page + Bytes))
    {
      return;
    }
  }

  Progress = &gMemoryDescriptor[*MemoryDescriptorCount];
  Progress->Address = Page;
  Progress->Length  = Bytes;
  mMemoryDescriptorCount++;
  // Keep the progress prefix separate, then reserve/map every remaining run.
  // Validate all physical ranges before adding any full-display descriptors.
  if (JumpFramebufferValid ()) {
    Map = (CONST CAMELLIA_FB_MAP *)(UINTN)JUMP_MAP_ADDRESS;
    for (Index = 0; Index < Map->RunCount; Index++) {
      RunAddress = Map->Run[Index].Address;
      RunLength = (UINT64)Map->Run[Index].Pages * JUMP_PAGE_SIZE;
      if (Index == 0) {
        RunAddress += Bytes;
        RunLength -= Bytes;
      }

      if (RunLength == 0) {
        continue;
      }

      Progress = &gMemoryDescriptor[mMemoryDescriptorCount++];
      *Progress = (EFI_MEMORY_REGION_DESCRIPTOR){
        "Jump Framebuffer", RunAddress, RunLength, AddMem, MEM_RES,
        UNCACHEABLE, Reserv, NS_UNCACHED_UNBUFFERED
      };
    }
  }

  if (JumpFramebufferValid ()) AddLoanPages ();
  *MemoryDescriptorCount = mMemoryDescriptorCount;
}
