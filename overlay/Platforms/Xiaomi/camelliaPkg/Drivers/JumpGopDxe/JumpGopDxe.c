// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/DevicePath.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DxeServicesTableLib.h>
#include "../../Include/JumpFramebuffer.h"
#include "../../Include/JumpLiveStatus.h"

STATIC CAMELLIA_FB_INFO mInfo;
STATIC CAMELLIA_FB_MAP mMap;
STATIC UINT32 *mRow;
STATIC EFI_HANDLE mHandle;
STATIC EFI_GRAPHICS_OUTPUT_MODE_INFORMATION mModeInfo;
STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE mMode;
STATIC struct {
  VENDOR_DEVICE_PATH Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} mDevicePath = {
  {{HARDWARE_DEVICE_PATH, HW_VENDOR_DP, {sizeof (VENDOR_DEVICE_PATH), 0}},
   EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID},
  {END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, {sizeof (EFI_DEVICE_PATH_PROTOCOL), 0}}
};

// Offset refers to the logical Linux scanout, not a linear physical address.
STATIC
VOID
TransferPixels (UINTN Offset, UINT32 *Buffer, UINTN Count, BOOLEAN Write, BOOLEAN Fill)
{
  UINTN Index;
  UINTN Bytes;
  UINTN Chunk;
  UINTN Pixel;
  volatile UINT32 *Video;

  for (Index = 0; (Index < mMap.RunCount) && (Count != 0); Index++) {
    Bytes = (UINTN)mMap.Run[Index].Pages * 4096;
    if (Offset >= Bytes) {
      Offset -= Bytes;
      continue;
    }

    Chunk = MIN (Count, (Bytes - Offset) / 4);
    Video = (volatile UINT32 *)(UINTN)(mMap.Run[Index].Address + Offset);
    for (Pixel = 0; Pixel < Chunk; Pixel++) {
      if (Write) {
        Video[Pixel] = Buffer[Fill ? 0 : Pixel];
      } else {
        Buffer[Pixel] = Video[Pixel];
      }
    }

    if (!Fill) {
      Buffer += Chunk;
    }

    Count -= Chunk;
    Offset = 0;
  }
}

STATIC
BOOLEAN
ScreenRectangle (UINTN X, UINTN Y, UINTN Width, UINTN Height)
{
  return (X < mInfo.Width) && (Y < mInfo.Height) &&
         (Width <= mInfo.Width - X) && (Height <= mInfo.Height - Y);
}

STATIC
EFI_STATUS
EFIAPI
GopBlt (
  EFI_GRAPHICS_OUTPUT_PROTOCOL *This,
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Buffer,
  EFI_GRAPHICS_OUTPUT_BLT_OPERATION Operation,
  UINTN Sx, UINTN Sy, UINTN Dx, UINTN Dy,
  UINTN Width, UINTN Height, UINTN Delta
  )
{
  UINTN Row;
  UINTN Y;
  UINTN Bx;
  UINTN By;
  UINTN Stride;
  UINTN LastRow;
  UINT32 *Pixels;
  EFI_TPL OldTpl;

  if ((This == NULL) || (Width == 0) || (Height == 0) ||
      ((UINT32)Operation >= EfiGraphicsOutputBltOperationMax))
  {
    return EFI_INVALID_PARAMETER;
  }

  if (((Operation == EfiBltVideoToBltBuffer || Operation == EfiBltVideoToVideo) &&
       !ScreenRectangle (Sx, Sy, Width, Height)) ||
      ((Operation != EfiBltVideoToBltBuffer) && !ScreenRectangle (Dx, Dy, Width, Height)) ||
      ((Operation != EfiBltVideoToVideo) && (Buffer == NULL)))
  {
    return EFI_INVALID_PARAMETER;
  }

  Stride = 0;
  if ((Operation == EfiBltVideoToBltBuffer) || (Operation == EfiBltBufferToVideo)) {
    Bx = Operation == EfiBltBufferToVideo ? Sx : Dx;
    By = Operation == EfiBltBufferToVideo ? Sy : Dy;
    Stride = Delta == 0 ? Width * 4 : Delta;
    if (((Stride & 3) != 0) || (Bx > MAX_UINTN / 4) ||
        (Bx * 4 > Stride) || (Width * 4 > Stride - Bx * 4) ||
        (By > MAX_UINTN - Height))
    {
      return EFI_INVALID_PARAMETER;
    }

    LastRow = By + Height - 1;
    if ((LastRow > MAX_UINTN / Stride) ||
        (Bx * 4 + Width * 4 > MAX_UINTN - LastRow * Stride) ||
        ((UINTN)Buffer > MAX_UINTN - (LastRow * Stride + Bx * 4 + Width * 4)))
    {
      return EFI_INVALID_PARAMETER;
    }
  }

  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  for (Row = 0; Row < Height; Row++) {
    // A row buffer plus reverse Y traversal handles all overlapping video copies.
    Y = (Operation == EfiBltVideoToVideo && Dy > Sy) ? Height - 1 - Row : Row;
    if (Operation == EfiBltVideoFill) {
      TransferPixels ((Dy + Y) * mInfo.Pitch + Dx * 4, (UINT32 *)Buffer, Width, TRUE, TRUE);
    } else if (Operation == EfiBltVideoToVideo) {
      TransferPixels ((Sy + Y) * mInfo.Pitch + Sx * 4, mRow, Width, FALSE, FALSE);
      TransferPixels ((Dy + Y) * mInfo.Pitch + Dx * 4, mRow, Width, TRUE, FALSE);
    } else if (Operation == EfiBltBufferToVideo) {
      Pixels = (UINT32 *)((UINT8 *)Buffer + (Sy + Y) * Stride + Sx * 4);
      TransferPixels ((Dy + Y) * mInfo.Pitch + Dx * 4, Pixels, Width, TRUE, FALSE);
    } else {
      Pixels = (UINT32 *)((UINT8 *)Buffer + (Dy + Y) * Stride + Dx * 4);
      TransferPixels ((Sy + Y) * mInfo.Pitch + Sx * 4, Pixels, Width, FALSE, FALSE);
    }
  }

  MemoryFence ();
  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
GopQuery (EFI_GRAPHICS_OUTPUT_PROTOCOL *This, UINT32 Number,
          UINTN *Size, EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info)
{
  if ((This == NULL) || (Size == NULL) || (Info == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (Number != 0) {
    return EFI_UNSUPPORTED;
  }

  *Info = AllocateCopyPool (sizeof (mModeInfo), &mModeInfo);
  if (*Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  *Size = sizeof (mModeInfo);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
GopSet (EFI_GRAPHICS_OUTPUT_PROTOCOL *This, UINT32 Number)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Black = {0, 0, 0, 0};

  if (Number != 0) {
    return EFI_UNSUPPORTED;
  }

  return GopBlt (This, &Black, EfiBltVideoFill, 0, 0, 0, 0, mInfo.Width, mInfo.Height, 0);
}

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL mGop = {GopQuery, GopSet, GopBlt, &mMode};

// Exercise the published methods on hardware before exposing the display.
// The last row also verifies a range far beyond the original progress prefix.
STATIC
EFI_STATUS
GopSelfTest (VOID)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Colors[3] = {
    {0x20, 0x20, 0xC0, 0}, {0x20, 0xC0, 0x20, 0}, {0xC0, 0x20, 0x20, 0}
  };
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Dark = {0x18, 0x10, 0x08, 0};
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Readback;
  EFI_STATUS Status;
  UINTN Index;
  UINTN Y;
  UINTN BandHeight;

  JumpLiveStage (89, "GOP BLT TEST NEXT");
  Status = GopBlt (&mGop, &Dark, EfiBltVideoFill, 0, 0, 0, 0,
                   mInfo.Width, mInfo.Height, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BandHeight = MAX (1U, mInfo.Height / 18);
  for (Index = 0; Index < 3; Index++) {
    Y = mInfo.Height / 2 + Index * BandHeight;
    Status = GopBlt (&mGop, &Colors[Index], EfiBltVideoFill, 0, 0,
                     0, Y, mInfo.Width, BandHeight, 0);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = GopBlt (&mGop, &Readback, EfiBltVideoToBltBuffer,
                     mInfo.Width / 2, Y, 0, 0, 1, 1, 0);
    if (EFI_ERROR (Status) || (CompareMem (&Readback, &Colors[Index], 4) != 0)) {
      return EFI_DEVICE_ERROR;
    }
  }

  Status = GopBlt (&mGop, &Readback, EfiBltVideoToBltBuffer,
                   mInfo.Width - 1, mInfo.Height - 1, 0, 0, 1, 1, 0);
  if (EFI_ERROR (Status) || (CompareMem (&Readback, &Dark, 4) != 0)) {
    return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
JumpGopEntry (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Descriptor;
  UINTN Index;
  UINT64 Cursor;
  UINT64 End;
  UINT64 Next;

  if (!JumpFramebufferValid ()) {
    JumpLiveStage (98, "INVALID FRAMEBUFFER MAP");
    return EFI_UNSUPPORTED;
  }

  CopyMem (&mInfo, (VOID *)(UINTN)0xA4000000ULL, sizeof (mInfo));
  CopyMem (&mMap, (VOID *)(UINTN)0xA4000100ULL, sizeof (mMap));
  for (Index = 0; Index < mMap.RunCount; Index++) {
    Cursor = mMap.Run[Index].Address;
    End = Cursor + (UINT64)mMap.Run[Index].Pages * 4096;
    while (Cursor < End) {
      Status = gDS->GetMemorySpaceDescriptor (Cursor, &Descriptor);
      if (EFI_ERROR (Status) || (Descriptor.GcdMemoryType != EfiGcdMemoryTypeReserved) ||
          (Descriptor.BaseAddress > Cursor) || (Descriptor.Length == 0) ||
          (Descriptor.Length > MAX_UINT64 - Descriptor.BaseAddress))
      {
        JumpLiveStage (98, "FRAMEBUFFER NOT RESERVED");
        return EFI_UNSUPPORTED;
      }

      Next = Descriptor.BaseAddress + Descriptor.Length;
      if (Next <= Cursor) {
        return EFI_UNSUPPORTED;
      }

      Cursor = MIN (Next, End);
    }
  }

  mRow = AllocatePool (mInfo.Width * sizeof (*mRow));
  if (mRow == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  mModeInfo.HorizontalResolution = mInfo.Width;
  mModeInfo.VerticalResolution = mInfo.Height;
  mModeInfo.PixelsPerScanLine = mInfo.Pitch / 4;
  // Scattered scanout cannot truthfully expose one physical linear framebuffer.
  mModeInfo.PixelFormat = PixelBltOnly;
  // Only expose the verified single-run XRGB8888 scanout.
  if ((mMap.RunCount == 1) && (mMap.Run[0].Address == 0x9C000000ULL) &&
      (mInfo.Base == mMap.Run[0].Address) && (mMap.Size <= 0x1000000ULL) &&
      ((UINT64)mMap.Run[0].Pages * 4096 <= 0x1000000ULL) &&
      ((UINT64)mInfo.Pitch * mInfo.Height <= mMap.Size)) {
    mModeInfo.PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
    mMode.FrameBufferBase = mInfo.Base;
    mMode.FrameBufferSize = (UINTN)mInfo.Pitch * mInfo.Height;
  }
  mMode.MaxMode = 1;
  mMode.Info = &mModeInfo;
  mMode.SizeOfInfo = sizeof (mModeInfo);
  Status = GopSelfTest ();
  if (EFI_ERROR (Status)) {
    JumpLiveStage (98, "GOP BLT READBACK FAILED");
    FreePool (mRow);
    mRow = NULL;
    return Status;
  }

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mHandle, &gEfiDevicePathProtocolGuid, &mDevicePath,
                  &gEfiGraphicsOutputProtocolGuid, &mGop, NULL);
  if (EFI_ERROR (Status)) {
    FreePool (mRow);
    mRow = NULL;
  } else {
    JumpLiveStage (88, "GOP BLT VERIFIED HII NEXT");
  }

  return Status;
}
