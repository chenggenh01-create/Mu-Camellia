// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Protocol/Bds.h>
#include <Protocol/Cpu.h>
#include <Protocol/HardwareInterrupt2.h>
#include <Protocol/Timer.h>
#include <Library/BaseLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "../../Include/JumpLiveStatus.h"

typedef struct {
  EFI_GUID  *Guid;
  UINT32     Flag;
  UINT32     Stage;
  EFI_EVENT  Event;
  VOID      *Registration;
} PROTOCOL_WATCH;

typedef struct {
  EFI_GUID  *Guid;
  UINT32     Stage;
  EFI_EVENT  Event;
} GROUP_WATCH;

STATIC PROTOCOL_WATCH mProtocols[] = {
  {&gEfiCpuArchProtocolGuid,       BIT0, 71, NULL, NULL},
  {&gHardwareInterrupt2ProtocolGuid, BIT1, 72, NULL, NULL},
  {&gEfiTimerArchProtocolGuid,     BIT2, 73, NULL, NULL},
  {&gEfiBdsArchProtocolGuid,       BIT3, 74, NULL, NULL}
};

STATIC GROUP_WATCH mGroups[] = {
  {&gEfiEndOfDxeEventGroupGuid,       75, NULL},
  {&gEfiEventReadyToBootGuid,         76, NULL},
};

STATIC UINT32  mSeen;
STATIC UINT32  mLastStage = 70;
STATIC BOOLEAN mHookFailure;

STATIC
VOID
PublishCheckpoint (
  IN UINT32 Stage
  )
{
  CHAR8 State[] = "CPU0 GIC0 TMR0 BDS0";

  State[3]  = (mSeen & BIT0) != 0 ? '1' : '0';
  State[8]  = (mSeen & BIT1) != 0 ? '1' : '0';
  State[13] = (mSeen & BIT2) != 0 ? '1' : '0';
  State[18] = (mSeen & BIT3) != 0 ? '1' : '0';
  mLastStage = MAX (mLastStage, Stage);
  JumpLiveStage (mHookFailure ? 99 : mLastStage, State);
}

STATIC
VOID
EFIAPI
ProtocolSeen (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  PROTOCOL_WATCH *Watch;
  VOID           *Interface;

  Watch = (PROTOCOL_WATCH *)Context;
  if (((mSeen & Watch->Flag) == 0) &&
      !EFI_ERROR (gBS->LocateProtocol (Watch->Guid, NULL, &Interface)))
  {
    mSeen |= Watch->Flag;
    PublishCheckpoint (Watch->Stage);
  }
}

STATIC
VOID
EFIAPI
GroupSignaled (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  GROUP_WATCH *Watch;

  Watch = (GROUP_WATCH *)Context;
  PublishCheckpoint (Watch->Stage);
}

STATIC
BOOLEAN
RegisterCheckpoints (
  VOID
  )
{
  EFI_STATUS Status;
  UINTN      Index;

  for (Index = 0; Index < ARRAY_SIZE (mProtocols); Index++) {
    Status = gBS->CreateEvent (
                    EVT_NOTIFY_SIGNAL,
                    TPL_CALLBACK,
                    ProtocolSeen,
                    &mProtocols[Index],
                    &mProtocols[Index].Event
                    );
    if (EFI_ERROR (Status)) {
      return FALSE;
    }

    Status = gBS->RegisterProtocolNotify (
                    mProtocols[Index].Guid,
                    mProtocols[Index].Event,
                    &mProtocols[Index].Registration
                    );
    if (EFI_ERROR (Status)) {
      gBS->CloseEvent (mProtocols[Index].Event);
      mProtocols[Index].Event = NULL;
      return FALSE;
    }

    // Also discover protocols installed before this driver was dispatched.
    // Signal the real event so all callbacks run at the same TPL.
    Status = gBS->SignalEvent (mProtocols[Index].Event);
    if (EFI_ERROR (Status)) {
      return FALSE;
    }
  }

  for (Index = 0; Index < ARRAY_SIZE (mGroups); Index++) {
    Status = gBS->CreateEventEx (
                    EVT_NOTIFY_SIGNAL,
                    TPL_CALLBACK,
                    GroupSignaled,
                    &mGroups[Index],
                    mGroups[Index].Guid,
                    &mGroups[Index].Event
                    );
    if (EFI_ERROR (Status)) {
      return FALSE;
    }
  }

  return TRUE;
}

EFI_STATUS
EFIAPI
JumpProgressEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Descriptor;
  UINT64                          Page;
  volatile UINT32                 *Pixels;
  UINTN                           Column;
  UINTN                           Bytes;

  Page = GetJumpProgressPage (&Bytes);
  if ((Page == 0) ||
      EFI_ERROR (gDS->GetMemorySpaceDescriptor (Page, &Descriptor)) ||
      (Descriptor.GcdMemoryType != EfiGcdMemoryTypeReserved))
  {
    return EFI_SUCCESS;
  }

  Pixels = (volatile UINT32 *)(UINTN)Page;
  for (Column = 0; Column < Bytes / sizeof (*Pixels); Column++) {
    Pixels[Column] = 0x000000FFU;
  }

  MemoryFence ();
  JumpLiveStage (70, "DXE DRIVER ENTERED");
  if (!RegisterCheckpoints ()) {
    mHookFailure = TRUE;
    PublishCheckpoint (99);
  }

  return EFI_SUCCESS;
}
