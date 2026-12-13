// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DxeServicesTableLib.h>
#include "../../Include/JumpLiveStatus.h"

#define PAYLOAD_BASE 0x98000000ULL
#define PAYLOAD_MAX  0x04000000ULL
STATIC EFI_BLOCK_IO_MEDIA mMedia;
STATIC EFI_HANDLE mHandle;
STATIC struct {
  VENDOR_DEVICE_PATH Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} mPath = {
  {{HARDWARE_DEVICE_PATH, HW_VENDOR_DP, {sizeof (VENDOR_DEVICE_PATH), 0}},
   {0x5d48f16d, 0x4974, 0x426c, {0x8a, 0x37, 0x61, 0xd8, 0xa7, 0xc6, 0xb3, 0x02}}},
  {END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE,
    {sizeof (EFI_DEVICE_PATH_PROTOCOL), 0}}
};

STATIC
EFI_STATUS
EFIAPI
PayloadReset (EFI_BLOCK_IO_PROTOCOL *This, BOOLEAN ExtendedVerification)
{
  return This == NULL ? EFI_INVALID_PARAMETER : EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PayloadRead (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba,
             UINTN Size, VOID *Buffer)
{
  UINT64 Blocks;

  if ((This == NULL) || (This->Media == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (MediaId != This->Media->MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  if (Size == 0) {
    return EFI_SUCCESS;
  }

  if ((Buffer == NULL) || ((UINTN)Buffer > MAX_UINTN - Size)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Size % 512) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Blocks = Size / 512;
  if ((Lba > This->Media->LastBlock) ||
      (Blocks > This->Media->LastBlock - Lba + 1))
  {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (Buffer, (VOID *)(UINTN)(PAYLOAD_BASE + Lba * 512), Size);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PayloadWrite (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba,
              UINTN Size, VOID *Buffer)
{
  if ((This == NULL) || (This->Media == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  return MediaId == This->Media->MediaId ? EFI_WRITE_PROTECTED : EFI_MEDIA_CHANGED;
}

STATIC
EFI_STATUS
EFIAPI
PayloadFlush (EFI_BLOCK_IO_PROTOCOL *This)
{
  return This == NULL ? EFI_INVALID_PARAMETER : EFI_SUCCESS;
}

STATIC EFI_BLOCK_IO_PROTOCOL mBlock = {
  EFI_BLOCK_IO_PROTOCOL_REVISION, &mMedia,
  PayloadReset, PayloadRead, PayloadWrite, PayloadFlush
};

EFI_STATUS
EFIAPI
JumpPayloadEntry (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  CONST volatile UINT64 *Handoff;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Descriptor;
  EFI_STATUS Status;
  UINT64 Size;
  UINT64 Cursor;
  UINT64 Next;

  Handoff = (CONST volatile UINT64 *)(UINTN)0xA4000780ULL;
  if ((Handoff[0] != 0x314D415249464555ULL) || (Handoff[1] != PAYLOAD_BASE) ||
      (Handoff[2] < 512) || (Handoff[2] > PAYLOAD_MAX) ||
      ((Handoff[2] & 511) != 0) || ((UINT32)Handoff[3] != 512))
  {
    return EFI_NOT_FOUND;
  }

  Size = Handoff[2];
  Cursor = PAYLOAD_BASE;
  while (Cursor < PAYLOAD_BASE + Size) {
    Status = gDS->GetMemorySpaceDescriptor (Cursor, &Descriptor);
    if (EFI_ERROR (Status) || (Descriptor.GcdMemoryType != EfiGcdMemoryTypeReserved) ||
        (Descriptor.BaseAddress > Cursor) ||
        (Descriptor.Length > MAX_UINT64 - Descriptor.BaseAddress))
    {
      return EFI_UNSUPPORTED;
    }

    Next = Descriptor.BaseAddress + Descriptor.Length;
    if (Next <= Cursor) {
      return EFI_UNSUPPORTED;
    }

    Cursor = MIN (Next, PAYLOAD_BASE + Size);
  }

  mMedia.MediaId = 1;
  mMedia.MediaPresent = TRUE;
  mMedia.ReadOnly = TRUE;
  mMedia.BlockSize = 512;
  mMedia.IoAlign = 1;
  mMedia.LastBlock = Size / 512 - 1;
  Status = gBS->InstallMultipleProtocolInterfaces (
    &mHandle, &gEfiDevicePathProtocolGuid, &mPath,
    &gEfiBlockIoProtocolGuid, &mBlock, NULL);
  if (!EFI_ERROR (Status)) {
    JumpLiveStage (91, "READ ONLY PAYLOAD DISK");
  }

  return Status;
}
