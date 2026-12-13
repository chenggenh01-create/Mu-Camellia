// SPDX-License-Identifier: BSD-2-Clause-Patent
// MT6833 board glue, based on the register/reset/DMA information in the
// user-supplied camellia-merlinx MtkUfsHcDxe. Linux preboot must keep UFS
// runtime power and clock gating disabled before the matching hot-jump module.
#include <Uefi.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/UfsHostController.h>
#include <Protocol/UfsHostControllerPlatform.h>
#include "../../Include/CamelliaUfs.h"
#include "../../Include/JumpLiveStatus.h"

#define HCI_BASE  0x11270000U
#define HCI_SIZE  0x2300U
#define INFRA     0x10001000U
#define MAX_DMA   64

typedef struct {
  EFI_PHYSICAL_ADDRESS Address;
  UINTN Pages;
  UINT64 OldAttributes;
} DMA_BUFFER;

typedef struct {
  VOID *Host;
  VOID *Bounce;
  UINTN Bytes;
  UINTN Pages;
  EDKII_UFS_HOST_CONTROLLER_OPERATION Operation;
} DMA_MAPPING;

STATIC EDKII_UFS_HOST_CONTROLLER_PROTOCOL mHc;
STATIC EDKII_UFS_HC_PLATFORM_PROTOCOL mPlatform;
STATIC DMA_BUFFER mBuffers[MAX_DMA];
STATIC CAMELLIA_UFS_INFO mInfo;
STATIC EFI_GUID mInfoGuid = CAMELLIA_UFS_INFO_GUID;
STATIC UINT64 mTrl;
STATIC UINT32 mSlot;
STATIC BOOLEAN mAwaitingOcs;
STATIC BOOLEAN mFirstRead = TRUE;
STATIC BOOLEAN mDeviceResetAttempted;
STATIC BOOLEAN mUicErrorArmed;

#pragma pack(1)
STATIC struct {
  VENDOR_DEVICE_PATH Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} mDevicePath = {
  {{HARDWARE_DEVICE_PATH, HW_VENDOR_DP, {sizeof (VENDOR_DEVICE_PATH), 0}},
   {0x7e2a4c34, 0x8b5d, 0x4f16, {0x9a, 0x73, 0x2c, 0x4e, 0x6d, 0x1f, 0x8b, 0x07}}},
  {END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, {sizeof (EFI_DEVICE_PATH_PROTOCOL), 0}}
};
#pragma pack()

STATIC EFI_STATUS EFIAPI
GetBar (EDKII_UFS_HOST_CONTROLLER_PROTOCOL *This, UINTN *Bar)
{
  if (Bar == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Bar = HCI_BASE;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
AllocateDma (EDKII_UFS_HOST_CONTROLLER_PROTOCOL *This, EFI_ALLOCATE_TYPE Type,
             EFI_MEMORY_TYPE MemoryType, UINTN Pages, VOID **Host, UINT64 Attributes)
{
  EFI_PHYSICAL_ADDRESS Address;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Desc;
  EFI_STATUS Status;
  UINTN Index;

  if ((Host == NULL) || (Pages == 0) || (Pages > MAX_UINT32 / EFI_PAGE_SIZE) ||
      ((MemoryType != EfiBootServicesData) && (MemoryType != EfiRuntimeServicesData))) {
    return EFI_INVALID_PARAMETER;
  }
  *Host = NULL;
  if (Attributes != 0) {
    return EFI_UNSUPPORTED;
  }
  for (Index = 0; Index < MAX_DMA; Index++) {
    if (mBuffers[Index].Pages == 0) {
      break;
    }
  }
  if (Index == MAX_DMA) {
    return EFI_OUT_OF_RESOURCES;
  }
  Address = MAX_UINT32;
  Status = gBS->AllocatePages (AllocateMaxAddress, MemoryType, Pages, &Address);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = gDS->GetMemorySpaceDescriptor (Address, &Desc);
  if (EFI_ERROR (Status)) {
    gBS->FreePages (Address, Pages);
    return Status;
  }
  // Clean while the original WB translation still exists. On Arm, WC maps
  // Normal NonCacheable; UC would map Device and fault on packed UPIU fields.
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Address, EFI_PAGES_TO_SIZE (Pages));
  Status = gDS->SetMemorySpaceAttributes (Address, EFI_PAGES_TO_SIZE (Pages),
             (Desc.Attributes & ~EFI_CACHE_ATTRIBUTE_MASK) | EFI_MEMORY_WC);
  if (EFI_ERROR (Status)) {
    gBS->FreePages (Address, Pages);
    return Status;
  }
  mBuffers[Index].Address = Address;
  mBuffers[Index].Pages = Pages;
  mBuffers[Index].OldAttributes = Desc.Attributes;
  *Host = (VOID *)(UINTN)Address;
  ZeroMem (*Host, EFI_PAGES_TO_SIZE (Pages));
  MemoryFence ();
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
FreeDma (EDKII_UFS_HOST_CONTROLLER_PROTOCOL *This, UINTN Pages, VOID *Host)
{
  UINTN Index;
  EFI_STATUS Status;

  for (Index = 0; Index < MAX_DMA; Index++) {
    if ((Pages != 0) && (mBuffers[Index].Pages == Pages) &&
        (mBuffers[Index].Address == (UINTN)Host)) {
      MemoryFence ();
      Status = gDS->SetMemorySpaceAttributes ((UINTN)Host,
                 EFI_PAGES_TO_SIZE (Pages), mBuffers[Index].OldAttributes);
      if (EFI_ERROR (Status)) {
        return Status;
      }
      Status = gBS->FreePages ((UINTN)Host, Pages);
      if (!EFI_ERROR (Status)) {
        if (mTrl == (UINTN)Host) {
          mTrl = 0;
          mAwaitingOcs = FALSE;
        }
        ZeroMem (&mBuffers[Index], sizeof (mBuffers[Index]));
      }
      return Status;
    }
  }
  return EFI_INVALID_PARAMETER;
}

STATIC EFI_STATUS EFIAPI
MapDma (EDKII_UFS_HOST_CONTROLLER_PROTOCOL *This,
        EDKII_UFS_HOST_CONTROLLER_OPERATION Operation, VOID *Host, UINTN *Bytes,
        EFI_PHYSICAL_ADDRESS *Device, VOID **Mapping)
{
  UINTN Index;
  UINTN Base;
  UINTN Length;
  DMA_MAPPING *Map;
  EFI_STATUS Status;

  if ((Host == NULL) || (Bytes == NULL) || (*Bytes == 0) ||
      (Device == NULL) || (Mapping == NULL) ||
      ((UINT32)Operation >= EdkiiUfsHcOperationMaximum) ||
      (*Bytes - 1 > MAX_UINTN - (UINTN)Host)) {
    return EFI_INVALID_PARAMETER;
  }
  *Mapping = NULL;
  if (Operation == EdkiiUfsHcOperationBusMasterCommonBuffer) {
    for (Index = 0; Index < MAX_DMA; Index++) {
      Base = (UINTN)mBuffers[Index].Address;
      Length = EFI_PAGES_TO_SIZE (mBuffers[Index].Pages);
      if ((Length != 0) && ((UINTN)Host >= Base) &&
          ((UINTN)Host - Base < Length) && (*Bytes <= Length - ((UINTN)Host - Base))) {
        *Device = (UINTN)Host;
        MemoryFence ();
        return EFI_SUCCESS;
      }
    }
    return EFI_UNSUPPORTED;
  }
  // A Normal-NC bounce buffer also handles unaligned user buffers and >4G
  // addresses, with no cache-line sharing or post-DMA writeback hazard.
  if (*Bytes > MAX_UINT32 - EFI_PAGE_MASK) {
    return EFI_BAD_BUFFER_SIZE;
  }
  Map = AllocateZeroPool (sizeof (*Map));
  if (Map == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Map->Pages = EFI_SIZE_TO_PAGES (*Bytes);
  Status = AllocateDma (This, AllocateMaxAddress, EfiBootServicesData, Map->Pages, &Map->Bounce, 0);
  if (EFI_ERROR (Status)) {
    FreePool (Map);
    return Status;
  }
  Map->Host = Host;
  Map->Bytes = *Bytes;
  Map->Operation = Operation;
  if (Operation == EdkiiUfsHcOperationBusMasterRead) {
    CopyMem (Map->Bounce, Host, *Bytes);
  }
  MemoryFence ();
  *Device = (UINTN)Map->Bounce;
  *Mapping = Map;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
UnmapDma (EDKII_UFS_HOST_CONTROLLER_PROTOCOL *This, VOID *Mapping)
{
  DMA_MAPPING *Map;
  EFI_STATUS Status;

  if (Mapping == NULL) {
    return EFI_SUCCESS;
  }
  Map = Mapping;
  MemoryFence ();
  if (Map->Operation == EdkiiUfsHcOperationBusMasterWrite) {
    CopyMem (Map->Host, Map->Bounce, Map->Bytes);
  }
  Status = FreeDma (This, Map->Pages, Map->Bounce);
  if (!EFI_ERROR (Status)) {
    FreePool (Map);
  }
  return Status;
}

STATIC EFI_STATUS EFIAPI
FlushDma (EDKII_UFS_HOST_CONTROLLER_PROTOCOL *This)
{
  // All bus-visible allocations are NC. Never write back stale descriptors
  // after completion; the controller's results already reside in memory.
  MemoryFence ();
  return EFI_SUCCESS;
}

STATIC BOOLEAN
ValidMmio (EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH Width, UINT64 Offset,
           UINTN Count, VOID *Buffer)
{
  // UFSHCI registers are 32-bit. Validate before arithmetic or touching MMIO.
  return (Buffer != NULL) && (Width == EfiUfsHcWidthUint32) &&
         ((Offset & 3) == 0) && (Offset < HCI_SIZE) &&
         (Count <= (HCI_SIZE - Offset) / sizeof (UINT32));
}

STATIC EFI_STATUS EFIAPI
ReadHc (EDKII_UFS_HOST_CONTROLLER_PROTOCOL *This,
        EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH Width, UINT64 Offset,
        UINTN Count, VOID *Buffer)
{
  UINTN Index;
  UINT32 Value;
  if (!ValidMmio (Width, Offset, Count, Buffer)) {
    return EFI_INVALID_PARAMETER;
  }
  if (mFirstRead && (Count != 0)) {
    JumpLiveStage (93, "UFS FIRST MMIO NEXT");
    mFirstRead = FALSE;
  }
  for (Index = 0; Index < Count; Index++, Offset += 4) {
    Value = MmioRead32 (HCI_BASE + (UINTN)Offset);
    CopyMem ((UINT8 *)Buffer + Index * 4, &Value, 4);
    switch (Offset) {
      case 0: mInfo.Cap = Value; break;
      case 8: mInfo.Version = Value; break;
      case 0x20:
        mInfo.LastIs = Value;
        if (mInfo.UicCommands == 0) {
          mUicErrorArmed = (Value & 0x4) == 0;
        } else if ((Value & 0x4) == 0) {
          mUicErrorArmed = TRUE;
        }
        // Capture the first new UIC error as soon as it appears. The layer
        // error registers can change before the command reports completion.
        if (((Value & 0x4) != 0) && mUicErrorArmed && (mInfo.UicCommands != 0) &&
            (mInfo.UicFirstErrorIs == 0)) {
          mInfo.UicFirstErrorIs = Value;
          mInfo.UicFirstErrorOpcode = mInfo.UicOpcode;
          mInfo.UicFirstErrorArg2 = MmioRead32 (HCI_BASE + 0x98);
          mInfo.UicFirstErrorHcs = MmioRead32 (HCI_BASE + 0x30);
          mInfo.UicErrorPa = MmioRead32 (HCI_BASE + 0x38);
          mInfo.UicErrorDl = MmioRead32 (HCI_BASE + 0x3C);
          mInfo.UicErrorN = MmioRead32 (HCI_BASE + 0x40);
          mInfo.UicErrorT = MmioRead32 (HCI_BASE + 0x44);
          mInfo.UicErrorDme = MmioRead32 (HCI_BASE + 0x48);
        }
        break;
      case 0x94: mInfo.UicArg1 = Value; break;
      case 0x98:
        mInfo.UicArg2 = Value;
        if ((mInfo.UicOpcode == 0x16) && (mInfo.LinkAttempts > 0) &&
            (mInfo.LinkAttempts <= 3)) {
          mInfo.LinkResults[mInfo.LinkAttempts - 1] = Value & 0xFF;
          mInfo.LinkHcs[mInfo.LinkAttempts - 1] = MmioRead32 (HCI_BASE + 0x30);
          // The first UE can precede UIC completion. Preserve any later
          // Data Link error at the completed-command result as well.
          mInfo.LinkDl[mInfo.LinkAttempts - 1] = MmioRead32 (HCI_BASE + 0x3C);
        }
        break;
      case 0x9C: mInfo.UicArg3 = Value; break;
      case 0x30: mInfo.Hcs = Value; break;
      case 0x34: mInfo.Hce = Value; break;
      case 0x58:
        if (mAwaitingOcs && (mTrl != 0) && ((Value & (BIT0 << mSlot)) == 0)) {
          mAwaitingOcs = FALSE;
          MemoryFence ();
          mInfo.LastOcs = *(volatile UINT32 *)(UINTN)(mTrl + mSlot * 32 + 8) & 0xFF;
        }
        break;
    }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
WriteHc (EDKII_UFS_HOST_CONTROLLER_PROTOCOL *This,
         EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH Width, UINT64 Offset,
         UINTN Count, VOID *Buffer)
{
  UINTN Index;
  UINT32 Value;
  if (!ValidMmio (Width, Offset, Count, Buffer)) {
    return EFI_INVALID_PARAMETER;
  }
  for (Index = 0; Index < Count; Index++, Offset += 4) {
    CopyMem (&Value, (UINT8 *)Buffer + Index * 4, 4);
    if (Offset == 0x50) {
      mTrl = (mTrl & 0xFFFFFFFF00000000ULL) | Value;
    } else if (Offset == 0x54) {
      mTrl = (mTrl & MAX_UINT32) | LShiftU64 (Value, 32);
    } else if (Offset == 0x90) {
      mInfo.UicCommands++;
      mInfo.UicOpcode = Value & 0xFF;
      if (mInfo.UicOpcode == 0x16) {
        mInfo.LinkAttempts++;
        if (mInfo.LinkAttempts <= 3) {
          // A timeout without reading ARG2 remains visibly incomplete.
          mInfo.LinkResults[mInfo.LinkAttempts - 1] = MAX_UINT32;
          mInfo.LinkHcs[mInfo.LinkAttempts - 1] = MAX_UINT32;
          mInfo.LinkDl[mInfo.LinkAttempts - 1] = MAX_UINT32;
        }
      }
    } else if (Offset == 0x94) {
      mInfo.UicArg1 = Value;
    } else if (Offset == 0x98) {
      mInfo.UicArg2 = Value;
    } else if (Offset == 0x9C) {
      mInfo.UicArg3 = Value;
    } else if ((Offset == 0x58) && (Value != 0)) {
      mSlot = (UINT32)LowBitSet32 (Value);
      mInfo.Commands++;
      mAwaitingOcs = TRUE;
      mInfo.LastOcs = MAX_UINT32;
      // Order descriptor/data writes before ringing the doorbell.
      MemoryFence ();
    }
    MmioWrite32 (HCI_BASE + (UINTN)Offset, Value);
    // Re-arm the snapshot if a caller acknowledges the UIC error itself.
    if ((Offset == 0x20) && ((Value & 0x4) != 0)) {
      mUicErrorArmed = TRUE;
    }
  }
  return EFI_SUCCESS;
}

STATIC UINT64
ResetDevice (UINTN Level)
{
  ARM_SMC_ARGS Args;
  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = 0xC2000276ULL;
  Args.Arg1 = 2;
  Args.Arg2 = Level;
  ArmCallSmc (&Args);
  return Args.Arg0;
}

STATIC UINT64
NotifyRefClockOn (VOID)
{
  ARM_SMC_ARGS Args;
  ZeroMem (&Args, sizeof (Args));
  Args.Arg0 = 0xC2000276ULL;
  Args.Arg1 = 8;
  Args.Arg2 = 1; // camellia 4.14: UFS_CTL(8, on, 0, 0).
  ArmCallSmc (&Args);
  return Args.Arg0;
}

STATIC EFI_STATUS
WaitRefClock (UINTN Round, BOOLEAN NeedReady)
{
  UINTN Retry;
  UINT32 Value;
  if (Round >= 3) return EFI_INVALID_PARAMETER;
  for (Retry = 0; Retry <= 30; Retry++) {
    Value = MmioRead32 (HCI_BASE + 0x144);
    mInfo.RefClkAfter[Round] = Value;
    mInfo.RefClkPolls[Round]++;
    // This candidate knows only the documented REQ/ACK register format.
    if ((Value & ~3U) != 0) return EFI_UNSUPPORTED;
    if ((Value == 3) || (!NeedReady && (Value == 0))) return EFI_SUCCESS;
    if (Retry != 30) MicroSecondDelay (100);
  }
  return EFI_TIMEOUT;
}

STATIC EFI_STATUS
EnsureRefClock (VOID)
{
  UINTN Round;
  UINT32 Value;
  EFI_STATUS Status;

  Round = mInfo.RefClkRuns;
  if (Round >= 3) {
    mInfo.RefClkStatus = EFI_OUT_OF_RESOURCES;
    return EFI_OUT_OF_RESOURCES;
  }
  mInfo.RefClkRuns++;
  mInfo.RefClkPreSmc[Round] = EFI_NOT_STARTED;
  mInfo.RefClkPolls[Round] = 0;
  Value = MmioRead32 (HCI_BASE + 0x144);
  mInfo.RefClkBefore[Round] = Value;
  mInfo.RefClkAfter[Round] = Value;
  Status = EFI_SUCCESS;
  if ((Value & ~3U) != 0) {
    Status = EFI_UNSUPPORTED;
    goto Done;
  }
  if (Value == 3) goto Done; // Already requested and acknowledged: preserve.
  if (Value == 1) {
    // An inherited request is not permission to invent a new off/on cycle.
    Status = WaitRefClock (Round, TRUE);
    if (!EFI_ERROR (Status)) MicroSecondDelay (32);
    goto Done;
  }
  if (Value == 2) {
    Status = WaitRefClock (Round, FALSE);
    if (EFI_ERROR (Status)) goto Done;
    if (mInfo.RefClkAfter[Round] == 3) {
      MicroSecondDelay (32);
      goto Done;
    }
  }

  // Only confirmed 0/0 reaches the known MTK clock-enable sequence.
  mInfo.RefClkPreSmc[Round] = NotifyRefClockOn ();
  if (mInfo.RefClkPreSmc[Round] != 0) {
    Status = EFI_DEVICE_ERROR;
    goto Done;
  }
  MmioWrite32 (HCI_BASE + 0x144, 1);
  Status = WaitRefClock (Round, TRUE);
  if (!EFI_ERROR (Status)) {
    // The release kernel waits for the clock to settle after ACK.
    MicroSecondDelay (32);
  }
Done:
  mInfo.RefClkStatus = Status;
  return Status;
}

// The caller initializes ARG2 to zero. The core commits ARG2/ARG3 only
// after it has seen completion and read both registers successfully.
STATIC BOOLEAN
HasUicResult (EFI_STATUS Status, UINT32 Arg2)
{
  return !EFI_ERROR (Status) || ((Status == EFI_DEVICE_ERROR) && ((Arg2 & 0xFF) != 0));
}

STATIC EFI_STATUS
PreLinkDme (EDKII_UFS_HC_DRIVER_INTERFACE *Interface, UINTN Round, UINTN Step,
            UINT32 Opcode, UINT32 Attribute, UINT32 *Value)
{
  EDKII_UIC_COMMAND Command;
  EFI_STATUS Status;

  if ((Interface == NULL) || (Interface->UfsExecUicCommand == NULL) ||
      (Value == NULL) || (Round >= 3) || (Step >= 4) ||
      (Attribute > 0xFFFF) || ((Opcode != 1) && (Opcode != 2))) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem (&Command, sizeof (Command));
  Command.Opcode = Opcode;
  Command.Arg1 = Attribute << 16; // Local attribute, selector zero.
  Command.Arg3 = *Value;
  mInfo.PreLinkStep = (UINT32)Step + 1;
  Status = Interface->UfsExecUicCommand (Interface, &Command);
  if (HasUicResult (Status, Command.Arg2)) {
    mInfo.PreLinkArg2[Round][Step] = Command.Arg2;
    mInfo.PreLinkArg3[Round][Step] = Command.Arg3;
  }
  if (!EFI_ERROR (Status) && ((Command.Arg2 & 0xFF) != 0)) {
    Status = EFI_DEVICE_ERROR;
  }
  mInfo.PreLinkStatus[Round][Step] = Status;
  mInfo.PreLinkOverallStatus = Status;
  if (!EFI_ERROR (Status)) {
    mInfo.PreLinkDone[Round] |= 1U << Step;
    if (Opcode == 1) {
      *Value = Command.Arg3;
    }
  }
  return Status;
}

STATIC EFI_STATUS
PrepareUniPro (EDKII_UFS_HC_DRIVER_INTERFACE *Interface)
{
  EFI_STATUS Status;
  UINTN Round;
  UINTN Step;
  UINT32 Value;

  // Keep the four possible pre-link steps for each HCE recovery round.
  // An unnecessary D0A8 SET stays marked EFI_NOT_STARTED.
  if (mInfo.PreLinkRuns == 0) {
    for (Round = 0; Round < 3; Round++) {
      mInfo.SavePowerBefore[Round] = MAX_UINT32;
      mInfo.SavePowerRequested[Round] = MAX_UINT32;
      for (Step = 0; Step < 4; Step++) {
        mInfo.PreLinkStatus[Round][Step] = EFI_NOT_STARTED;
        mInfo.PreLinkArg2[Round][Step] = MAX_UINT32;
        mInfo.PreLinkArg3[Round][Step] = MAX_UINT32;
      }
    }
  }
  Round = mInfo.PreLinkRuns;
  mInfo.PreLinkStep = 0;
  mInfo.PreLinkOverallStatus = EFI_NOT_STARTED;
  if (Round >= 3) {
    mInfo.PreLinkOverallStatus = EFI_OUT_OF_RESOURCES;
    return EFI_OUT_OF_RESOURCES;
  }
  mInfo.PreLinkRuns++;
  if ((Interface == NULL) || (Interface->UfsExecUicCommand == NULL)) {
    mInfo.PreLinkOverallStatus = EFI_INVALID_PARAMETER;
    mInfo.PreLinkStatus[Round][0] = EFI_INVALID_PARAMETER;
    return EFI_INVALID_PARAMETER;
  }

  Value = 0;
  Status = PreLinkDme (Interface, Round, 0, 1, 0xD0A8, &Value);
  if (EFI_ERROR (Status)) return Status;
  // The release kernel clears VENDOR_UNIPROPOWERDOWNCONTROL only when
  // the local DME reports the documented power-down state.
  if (Value == 1) {
    Value = 0;
    Status = PreLinkDme (Interface, Round, 1, 2, 0xD0A8, &Value);
    if (EFI_ERROR (Status)) return Status;
  }
  Value = 0;
  Status = PreLinkDme (Interface, Round, 2, 1, 0xD0A6, &Value);
  if (EFI_ERROR (Status)) return Status;

  // GET must succeed before this read/modify/write. Preserve every bit
  // except deep-stall bit 6; never substitute zero after a failed GET.
  mInfo.SavePowerBefore[Round] = Value;
  Value &= ~BIT6;
  mInfo.SavePowerRequested[Round] = Value;
  return PreLinkDme (Interface, Round, 3, 2, 0xD0A6, &Value);
}

STATIC EFI_STATUS
DisableLocalTxLcc (EDKII_UFS_HC_DRIVER_INTERFACE *Interface)
{
  EDKII_UIC_COMMAND Command;
  EFI_STATUS Status;

  mInfo.LccArg2 = MAX_UINT32;
  if ((Interface == NULL) || (Interface->UfsExecUicCommand == NULL)) {
    mInfo.LccStatus = EFI_INVALID_PARAMETER;
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (&Command, sizeof (Command));
  Command.Opcode = 2;            // Local DME_SET.
  Command.Arg1 = 0x155E0000U;    // PA_LOCALTXLCCENABLE, selector zero.
  Status = Interface->UfsExecUicCommand (Interface, &Command);
  mInfo.LccStatus = Status;
  if (!HasUicResult (Status, Command.Arg2)) {
    return Status;
  }

  // The core publishes ARG2 only after reading both completion arguments.
  // Like the release kernel's post-link hook, tolerate a completed DME
  // rejection of this optional setting and preserve its result for BDS.
  mInfo.LccArg2 = Command.Arg2;
  if ((Command.Arg2 & 0xFF) != 0) {
    mInfo.LccStatus = EFI_DEVICE_ERROR;
  }
  return EFI_SUCCESS;
}

// MiCode camellia-r-oss 4b6c276a: ufs-mtk.c defaults scrambling off
// and sets PA_SCRAMBLING (0x1585) before LinkStartup. Query first, preserve
// an existing zero, and verify the resulting local attribute. Never peer GET.
STATIC EFI_STATUS
ScrambleDme (EDKII_UFS_HC_DRIVER_INTERFACE *Interface, UINTN Round,
             UINTN Step, UINT32 Opcode, UINT32 *Value)
{
  EDKII_UIC_COMMAND Command;
  EFI_STATUS Status;
  if ((Interface == NULL) || (Interface->UfsExecUicCommand == NULL) ||
      (Value == NULL) || (Round >= 3) || (Step >= 3) ||
      ((Opcode != 1) && (Opcode != 2))) return EFI_INVALID_PARAMETER;
  ZeroMem (&Command, sizeof (Command));
  Command.Opcode = Opcode;
  Command.Arg1 = 0x15850000U;
  Command.Arg3 = *Value;
  Status = Interface->UfsExecUicCommand (Interface, &Command);
  if (HasUicResult (Status, Command.Arg2)) {
    mInfo.ScrambleArg2[Round][Step] = Command.Arg2;
  }
  if (!EFI_ERROR (Status) && ((Command.Arg2 & 0xFF) != 0)) {
    Status = EFI_DEVICE_ERROR;
  }
  mInfo.ScrambleStatus[Round][Step] = Status;
  if (!EFI_ERROR (Status) && (Opcode == 1)) *Value = Command.Arg3;
  return Status;
}

STATIC EFI_STATUS
EnsureScrambling (EDKII_UFS_HC_DRIVER_INTERFACE *Interface)
{
  UINTN Round;
  UINTN Step;
  UINT32 Value;
  EFI_STATUS Status;
  Round = mInfo.ScrambleRuns;
  if (Round >= 3) {
    mInfo.ScrambleOverallStatus = EFI_OUT_OF_RESOURCES;
    return EFI_OUT_OF_RESOURCES;
  }
  mInfo.ScrambleRuns++;
  mInfo.ScrambleBefore[Round] = MAX_UINT32;
  mInfo.ScrambleAfter[Round] = MAX_UINT32;
  for (Step = 0; Step < 3; Step++) {
    mInfo.ScrambleStatus[Round][Step] = EFI_NOT_STARTED;
    mInfo.ScrambleArg2[Round][Step] = MAX_UINT32;
  }
  Value = 0;
  Status = ScrambleDme (Interface, Round, 0, 1, &Value);
  if (EFI_ERROR (Status)) goto Done;
  mInfo.ScrambleBefore[Round] = Value;
  if (Value > 1) {
    Status = EFI_UNSUPPORTED;
    goto Done;
  }
  if (Value == 1) {
    Value = 0;
    Status = ScrambleDme (Interface, Round, 1, 2, &Value);
    if (EFI_ERROR (Status)) goto Done;
    mInfo.ScrambleChangedMask |= 1U << Round;
  }
  Value = 0;
  Status = ScrambleDme (Interface, Round, 2, 1, &Value);
  if (EFI_ERROR (Status)) goto Done;
  mInfo.ScrambleAfter[Round] = Value;
  if (Value != 0) Status = EFI_DEVICE_ERROR;
Done:
  mInfo.ScrambleOverallStatus = Status;
  return Status;
}

STATIC VOID
SnapshotInheritedHci (VOID)
{
  // Passive standard HCI reads only, before stopping Linux's inherited HCE.
  mInfo.InheritedHci[0] = MmioRead32 (HCI_BASE + 0x34); // HCE
  mInfo.InheritedHci[1] = MmioRead32 (HCI_BASE + 0x30); // HCS
  mInfo.InheritedHci[2] = MmioRead32 (HCI_BASE + 0x20); // IS
  mInfo.InheritedHci[3] = MmioRead32 (HCI_BASE + 0x24); // IE
  mInfo.InheritedHci[4] = MmioRead32 (HCI_BASE + 0x18); // AHIT
  mInfo.InheritedHci[5] = MmioRead32 (HCI_BASE + 0x58); // UTRLDBR
  mInfo.InheritedHci[6] = MmioRead32 (HCI_BASE + 0x78); // UTMRLDBR
  mInfo.InheritedHciValid = 1;
}

STATIC EFI_STATUS
WaitForIdleRequests (VOID)
{
  UINTN Retry;
  UINT32 Hce;

  // Sample the current lists on each enable, including a new driver binding.
  Hce = MmioRead32 (HCI_BASE + 0x34);
  mInfo.TakeoverTrDbr = MmioRead32 (HCI_BASE + 0x58);
  mInfo.TakeoverTmDbr = MmioRead32 (HCI_BASE + 0x78);
  if ((Hce & BIT0) == 0) {
    return EFI_SUCCESS;
  }

  // Observe both doorbells without clearing them or changing either list.
  for (Retry = 0; (mInfo.TakeoverTrDbr | mInfo.TakeoverTmDbr) != 0; Retry++) {
    if (Retry == 1000) {
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (100);
    mInfo.TakeoverTrDbr = MmioRead32 (HCI_BASE + 0x58);
    mInfo.TakeoverTmDbr = MmioRead32 (HCI_BASE + 0x78);
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
PrepareHceEnable (VOID)
{
  BOOLEAN FirstDeviceReset;
  UINTN Retry;

  if (!mInfo.InheritedHciValid) {
    SnapshotInheritedHci ();
    mInfo.RefClkInherited = MmioRead32 (HCI_BASE + 0x144);
  }

  mInfo.TakeoverStatus = WaitForIdleRequests ();
  if (EFI_ERROR (mInfo.TakeoverStatus)) {
    return mInfo.TakeoverStatus;
  }

  MmioWrite32 (HCI_BASE + 0x24, 0);
  MmioWrite32 (HCI_BASE + 0x34, 0);
  for (Retry = 0; (MmioRead32 (HCI_BASE + 0x34) & BIT0) != 0; Retry++) {
    if (Retry == 1000) {
      return EFI_TIMEOUT;
    }
    MicroSecondDelay (100);
  }

  // Retry once with UniPro reset alone, then repeat the device reset.
  FirstDeviceReset = !mDeviceResetAttempted || (mInfo.PreLinkRuns == 2);
  if (FirstDeviceReset) {
    mDeviceResetAttempted = TRUE;
    mInfo.ResetAssert = ResetDevice (0);
    MicroSecondDelay (15);
    mInfo.ResetRelease = ResetDevice (1);
    MicroSecondDelay (15000);
  }
  if ((mInfo.ResetAssert != 0) || (mInfo.ResetRelease != 0)) {
    return EFI_DEVICE_ERROR;
  }

  // MT6853 INFRA W1S/W1C. Keep M-PHY and crypto untouched.
  MmioWrite32 (INFRA + 0x130, BIT15);
  if (mInfo.PreLinkRuns != 0) {
    MmioWrite32 (INFRA + 0x140, BIT7);
  }
  MicroSecondDelay (100);
  if (mInfo.PreLinkRuns != 0) {
    MmioWrite32 (INFRA + 0x144, BIT7);
  }
  MmioWrite32 (INFRA + 0x134, BIT15);
  MicroSecondDelay (100);
  if (mInfo.PreLinkRuns == 0) {
    mInfo.RefClkPostReset = MmioRead32 (HCI_BASE + 0x144);
  }
  MmioWrite32 (HCI_BASE + 0x24, 0);
  MmioWrite32 (HCI_BASE + 0x18, 0); // Keep autonomous Hibern8 disabled.
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
PlatformCallback (EFI_HANDLE Controller,
                  EDKII_UFS_HC_PLATFORM_CALLBACK_PHASE Phase, VOID *Data)
{
  EFI_STATUS Status;
  if ((Data == NULL) && (Phase != EdkiiUfsHcLinkReady)) {
    return EFI_INVALID_PARAMETER;
  }
  mInfo.Phases |= 1U << Phase;
  switch (Phase) {
    case EdkiiUfsHcPreHce:
      JumpLiveStage (94, "UFS WAIT IDLE AND RESET HCI");
      return PrepareHceEnable ();
    case EdkiiUfsHcPostHce:
      JumpLiveStage (95, "UFS HCE ENABLED");
      return EFI_SUCCESS;
    case EdkiiUfsHcPreLinkStartup:
      mInfo.LinkEntryIs = MmioRead32 (HCI_BASE + 0x20);
      mUicErrorArmed = (mInfo.LinkEntryIs & 0x4) == 0;
      JumpLiveStage (96, "UFS REFCLK THEN UNIPRO PRELINK");
      Status = EnsureRefClock ();
      if (EFI_ERROR (Status)) return Status;
      Status = PrepareUniPro ((EDKII_UFS_HC_DRIVER_INTERFACE *)Data);
      if (EFI_ERROR (Status)) return Status;
      return EnsureScrambling ((EDKII_UFS_HC_DRIVER_INTERFACE *)Data);
    case EdkiiUfsHcLinkReady:
      return DisableLocalTxLcc ((EDKII_UFS_HC_DRIVER_INTERFACE *)Data);
    case EdkiiUfsHcPostLinkStartup:
      // Current Mu calls this after NOP and fDeviceInit, before LUN scanning.
      JumpLiveStage (97, "UFS DEVICE INIT PASSED LUNS NEXT");
      return EFI_SUCCESS;
    default:
      return EFI_INVALID_PARAMETER;
  }
}

// The three link attempts belong to one DriverBinding.Start. A later bind
// starts fresh while retaining the original Linux handoff and device pulse.
STATIC VOID
ResetBindingReport (UINT32 Capabilities, UINT32 Version)
{
  CAMELLIA_UFS_INFO Next = { 0 };

  Next.Cap = Capabilities;
  Next.Version = Version;
  Next.InheritedHciValid = mInfo.InheritedHciValid;
  CopyMem (Next.InheritedHci, mInfo.InheritedHci, sizeof (Next.InheritedHci));
  Next.RefClkInherited = mInfo.RefClkInherited;
  Next.RefClkPostReset = mInfo.RefClkPostReset;
  Next.ResetAssert = mDeviceResetAttempted ? mInfo.ResetAssert : EFI_NOT_STARTED;
  Next.ResetRelease = mDeviceResetAttempted ? mInfo.ResetRelease : EFI_NOT_STARTED;
  Next.LastOcs = MAX_UINT32;
  Next.ConnectStatus = EFI_NOT_STARTED;
  Next.TakeoverStatus = EFI_NOT_STARTED;
  Next.PreLinkOverallStatus = EFI_NOT_STARTED;
  Next.RefClkStatus = EFI_NOT_STARTED;
  Next.ScrambleOverallStatus = EFI_NOT_STARTED;
  Next.LccStatus = EFI_NOT_STARTED;
  Next.LccArg2 = MAX_UINT32;
  mInfo = Next;
  mTrl = 0;
  mAwaitingOcs = FALSE;
  mUicErrorArmed = FALSE;
}

STATIC EFI_STATUS EFIAPI
BeginControllerBinding (EFI_HANDLE Controller, EDKII_UFS_HC_INFO *HcInfo)
{
  if (HcInfo == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ResetBindingReport (HcInfo->Capabilities, HcInfo->Version);
  return EFI_SUCCESS;
}

EFI_STATUS EFIAPI
MtkUfsHcInitialize (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_HANDLE Handle;
  mHc.GetUfsHcMmioBar = GetBar;
  mHc.AllocateBuffer = AllocateDma;
  mHc.FreeBuffer = FreeDma;
  mHc.Map = MapDma;
  mHc.Unmap = UnmapDma;
  mHc.Flush = FlushDma;
  mHc.Read = ReadHc;
  mHc.Write = WriteHc;
  mPlatform.Version = EDKII_UFS_HC_PLATFORM_PROTOCOL_VERSION;
  mPlatform.OverrideHcInfo = BeginControllerBinding;
  mPlatform.Callback = PlatformCallback;
  mPlatform.NotifyLinkReady = TRUE;
  // Do not persistently rewrite bRefClkFreq in this read-only test.
  mPlatform.RefClkFreq = EdkiiUfsCardRefClkFreqObsolete;
  ResetBindingReport (0, 0);
  Handle = NULL;
  // Publish only. The Boot Manager connects this after a visible report exists.
  return gBS->InstallMultipleProtocolInterfaces (&Handle,
           &gEdkiiUfsHostControllerProtocolGuid, &mHc,
           &gEdkiiUfsHcPlatformProtocolGuid, &mPlatform,
           &gEfiDevicePathProtocolGuid, &mDevicePath,
           &mInfoGuid, &mInfo, NULL);
}
