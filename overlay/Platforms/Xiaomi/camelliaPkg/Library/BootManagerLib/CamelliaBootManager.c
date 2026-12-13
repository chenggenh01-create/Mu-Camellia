#include <IndustryStandard/Acpi63.h>
#include <Guid/Acpi.h>
// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Library/DevicePathLib.h>
#include <Protocol/UfsHostController.h>
#include "../../Include/CamelliaUfs.h"
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/GraphicsOutput.h>
#include <Guid/FileInfo.h>
#include <Guid/EventGroup.h>
#include <IndustryStandard/PeImage.h>
#include <Library/UefiLib.h>
#include <Protocol/LoadedImage.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/IoLib.h>
#include <Library/BaseMemoryLib.h>
#include "../../Include/JumpLiveStatus.h"
#include "CamelliaUsbReport.h"

// The release jump module copies the whole FD from this boot's initramfs.
// Its final page is a board-defined data region outside the firmware volume.
#define USB_HANDOFF_BASE  0xA01FF000U
#define USB_HANDOFF_READY 0x59444152U
// MT6833 IFRAO4 clock gate status. ifrao_ssusb is active when bit 1 is clear.
#define INFRA_USB_CLOCK_STATUS  0x100010ACU
#define TOP_USB_CLOCK_CONFIG    0x100000A0U
STATIC CHAR8   mUsbReport[CAMELLIA_USB_REPORT_LIMIT];
STATIC UINTN   mUsbLength;
STATIC BOOLEAN mUsbOverflow;

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL *mReportGop;
STATIC UINT32 *mReportRow;
STATIC UINTN mY;

STATIC
VOID
ReportLine (CONST CHAR8 *Text)
{
  UINTN Row;
  UINTN X;
  UINTN Character;
  UINTN GlyphX;
  UINTN Length;
  UINTN Width;

  Length = AsciiStrLen (Text);
  if (!mUsbOverflow && (Length < sizeof (mUsbReport) - mUsbLength)) {
    CopyMem (mUsbReport + mUsbLength, Text, Length);
    mUsbLength += Length;
    mUsbReport[mUsbLength++] = '\n';
  } else {
    mUsbOverflow = TRUE;
  }

  if ((mReportGop == NULL) || (mReportRow == NULL)) {
    return;
  }

  Width = mReportGop->Mode->Info->HorizontalResolution;
  if (mY + 28 > mReportGop->Mode->Info->VerticalResolution) {
    return;
  }

  for (Row = 0; Row < 28; Row++) {
    for (X = 0; X < Width; X++) {
      mReportRow[X] = 0x000C0C0CU;
      if ((X >= 12) && (Row < 21)) {
        Character = (X - 12) / 18;
        GlyphX = ((X - 12) / 3) % 6;
        if ((Character < Length) && (GlyphX < 5) &&
            ((JumpLiveGlyph (Text[Character], Row / 3) & (1U << (4 - GlyphX))) != 0))
        {
          mReportRow[X] = 0x00FFFFFFU;
        }
      }
    }

    mReportGop->Blt (mReportGop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)mReportRow,
      EfiBltBufferToVideo, 0, 0, 0, mY + Row, Width, 1, 0);
  }

  mY += 28;
}

STATIC
VOID
ReportValue (CONST CHAR8 *Label, UINT64 Value)
{
  CHAR8 Line[48];
  AsciiSPrint (Line, sizeof (Line), "%a %016lx", Label, Value);
  ReportLine (Line);
}

STATIC VOID
ReportPair32 (CONST CHAR8 *Label, UINT32 First, UINT32 Second)
{
  CHAR8 Line[48];
  AsciiSPrint (Line, sizeof (Line), "%a %08x %08x", Label, First, Second);
  ReportLine (Line);
}

STATIC EFI_GUID mUfsInfoGuid = CAMELLIA_UFS_INFO_GUID;

STATIC VOID
ReportUfsInfo (VOID)
{
  CAMELLIA_UFS_INFO *Info;
  UINTN Index;
  UINTN Round;
  CHAR8 Label[32];
  if (EFI_ERROR (gBS->LocateProtocol (&mUfsInfoGuid, NULL, (VOID **)&Info))) {
    ReportLine ("UFS HOST DRIVER MISSING");
    return;
  }
  ReportValue ("UFS CONNECT STATUS", Info->ConnectStatus);
  ReportValue ("UFS CAP", Info->Cap);
  ReportValue ("UFS VERSION", Info->Version);
  ReportValue ("UFS CALLBACK PHASES", Info->Phases);
  ReportValue ("UFS RESET ASSERT", Info->ResetAssert);
  ReportValue ("UFS RESET RELEASE", Info->ResetRelease);
  ReportValue ("UFS COMMAND COUNT", Info->Commands);
  ReportValue ("UFS LAST IS", Info->LastIs);
  ReportValue ("UFS LAST OCS", Info->LastOcs);
  ReportValue ("UFS HCS", Info->Hcs);
  ReportValue ("UFS HCE", Info->Hce);
  ReportValue ("UIC COMMAND COUNT", Info->UicCommands);
  ReportValue ("UIC OPCODE", Info->UicOpcode);
  ReportValue ("UIC ARG2 RESULT", Info->UicArg2);
  ReportValue ("LINK ENTRY IS", Info->LinkEntryIs);
  ReportValue ("FIRST UIC ERROR IS", Info->UicFirstErrorIs);
  ReportValue ("FIRST ERROR OPCODE", Info->UicFirstErrorOpcode);
  ReportValue ("FIRST ERROR ARG2", Info->UicFirstErrorArg2);
  ReportValue ("FIRST ERROR HCS", Info->UicFirstErrorHcs);
  ReportValue ("UIC ERROR PA", Info->UicErrorPa);
  ReportValue ("UIC ERROR DL", Info->UicErrorDl);
  ReportValue ("UIC ERROR NETWORK", Info->UicErrorN);
  ReportValue ("UIC ERROR TRANSPORT", Info->UicErrorT);
  ReportValue ("UIC ERROR DME", Info->UicErrorDme);
  ReportValue ("REFCLK INHERITED", Info->RefClkInherited);
  ReportValue ("REFCLK POSTRESET", Info->RefClkPostReset);
  ReportValue ("REFCLK RUNS", Info->RefClkRuns);
  ReportValue ("REFCLK STATUS", Info->RefClkStatus);
  if ((Info->Commands == 0) && (Info->RefClkRuns != 0)) {
    Round = MIN ((UINTN)Info->RefClkRuns, (UINTN)3) - 1;
    ReportPair32 ("REFCLK BEFORE AFTER", Info->RefClkBefore[Round], Info->RefClkAfter[Round]);
    ReportValue ("REFCLK PRE SMC", Info->RefClkPreSmc[Round]);
  }
  if ((Info->Commands == 0) && (Info->InheritedHciValid != 0)) {
    ReportPair32 ("INH HCE HCS", Info->InheritedHci[0], Info->InheritedHci[1]);
    ReportPair32 ("INH IS IE", Info->InheritedHci[2], Info->InheritedHci[3]);
    ReportPair32 ("INH AHIT DBR", Info->InheritedHci[4], Info->InheritedHci[5]);
    ReportValue ("INH TMDBR", Info->InheritedHci[6]);
    ReportValue ("TAKEOVER IDLE STATUS", Info->TakeoverStatus);
    ReportPair32 ("LAST TRDBR TMDBR", Info->TakeoverTrDbr, Info->TakeoverTmDbr);
  }
  if ((Info->Commands == 0) && (Info->ScrambleRuns != 0)) {
    Round = MIN ((UINTN)Info->ScrambleRuns, (UINTN)3) - 1;
    ReportValue ("SCRAMBLE RUNS", Info->ScrambleRuns);
    ReportValue ("SCRAMBLE STATUS", Info->ScrambleOverallStatus);
    ReportPair32 ("SC BEFORE AFTER", Info->ScrambleBefore[Round], Info->ScrambleAfter[Round]);
    ReportValue ("SC GET1 STATUS", Info->ScrambleStatus[Round][0]);
    ReportValue ("SC SET STATUS", Info->ScrambleStatus[Round][1]);
    ReportValue ("SC GET2 STATUS", Info->ScrambleStatus[Round][2]);
    AsciiSPrint (Label, sizeof (Label), "%08x %08x %08x",
      Info->ScrambleArg2[Round][0], Info->ScrambleArg2[Round][1], Info->ScrambleArg2[Round][2]);
    ReportLine ("SC ARG2 GET1 SET GET2");
    ReportLine (Label);
  }
  if (Info->LccStatus != EFI_NOT_STARTED) {
    ReportValue ("POSTLINK LCC STATUS", Info->LccStatus);
    ReportValue ("POSTLINK LCC ARG2", Info->LccArg2);
  }
  ReportValue ("LINK ATTEMPTS", Info->LinkAttempts);
  ReportValue ("PRELINK RUNS", Info->PreLinkRuns);
  ReportValue ("PRELINK STEP", Info->PreLinkStep);
  ReportValue ("PRELINK STATUS", Info->PreLinkOverallStatus);
  if ((Info->Commands == 0) && (Info->PreLinkRuns != 0)) {
    Round = MIN ((UINTN)Info->PreLinkRuns, (UINTN)3) - 1;
    ReportValue ("PRELINK DONE MASK", Info->PreLinkDone[Round]);
    if ((Info->PreLinkDone[Round] & BIT0) != 0) {
      ReportValue ("D0A8 READ", Info->PreLinkArg3[Round][0]);
    }
    ReportPair32 ("D0A6 READ REQUEST", Info->SavePowerBefore[Round], Info->SavePowerRequested[Round]);
    ReportLine ("P1/2 D0A8 GET/SET   P3/4 D0A6 GET/SET");
    ReportLine ("STEP EFI STATUS       UIC ARG2");
    for (Index = 0; Index < 4; Index++) {
      AsciiSPrint (Label, sizeof (Label), "P%u %016lx %08x", (UINT32)Index + 1,
        Info->PreLinkStatus[Round][Index], Info->PreLinkArg2[Round][Index]);
      ReportLine (Label);
    }
  }
  // Detailed failed-link attempts are useful before UTP. Once requests are
  // submitted, leave room for the actual disk geometry/read report below.
  if (Info->Commands == 0) {
    for (Index = 0; Index < MIN ((UINTN)Info->LinkAttempts, (UINTN)3); Index++) {
      AsciiSPrint (Label, sizeof (Label), "TRY%u RESULT", (UINT32)Index + 1);
      ReportValue (Label, Info->LinkResults[Index]);
      AsciiSPrint (Label, sizeof (Label), "TRY%u HCS", (UINT32)Index + 1);
      ReportValue (Label, Info->LinkHcs[Index]);
      AsciiSPrint (Label, sizeof (Label), "TRY%u FINAL DL", (UINT32)Index + 1);
      ReportValue (Label, Info->LinkDl[Index]);
    }
  }
}

STATIC BOOLEAN
IsUfsDisk (EFI_HANDLE Handle)
{
  EFI_DEVICE_PATH_PROTOCOL *Path;
  UINTN Index;
  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&Path))) {
    return FALSE;
  }
  for (Index = 0; Index < 64 && !IsDevicePathEnd (Path); Index++) {
    if (DevicePathNodeLength (Path) < sizeof (*Path)) {
      return FALSE;
    }
    if ((DevicePathType (Path) == MESSAGING_DEVICE_PATH) &&
        (DevicePathSubType (Path) == MSG_UFS_DP)) {
      return TRUE;
    }
    Path = NextDevicePathNode (Path);
  }
  return FALSE;
}

STATIC VOID
ReportUfsDisks (VOID)
{
  EFI_HANDLE *Handles;
  EFI_BLOCK_IO_PROTOCOL *Block;
  EFI_STATUS Status;
  UINTN Count;
  UINTN Index;
  UINTN Seen;
  VOID *First;
  VOID *Second;
  UINTN Alignment;

  Seen = 0;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid,
                                          NULL, &Count, &Handles))) {
    return;
  }
  for (Index = 0; Index < Count && Seen < 3; Index++) {
    if (!IsUfsDisk (Handles[Index]) ||
        EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&Block)) ||
        Block->Media->LogicalPartition) {
      continue;
    }
    ReportValue ("UFS DISK INDEX", Seen++);
    ReportValue ("BLOCK BYTES", Block->Media->BlockSize);
    ReportValue ("LAST LBA", Block->Media->LastBlock);
    if ((Block->Media->BlockSize == 0) || (Block->Media->BlockSize > 4096) ||
        ((4096 % Block->Media->BlockSize) != 0) ||
        (Block->Media->LastBlock < 4096 / Block->Media->BlockSize) ||
        (Block->Media->IoAlign > 0x10000)) {
      ReportLine ("UNSUPPORTED TEST GEOMETRY");
      continue;
    }
    Alignment = MAX ((UINTN)Block->Media->IoAlign, EFI_PAGE_SIZE);
    if ((Alignment & (Alignment - 1)) != 0) {
      continue;
    }
    First = AllocateAlignedPages (1, Alignment);
    Second = AllocateAlignedPages (1, Alignment);
    if ((First == NULL) || (Second == NULL)) {
      if (First != NULL) FreeAlignedPages (First, 1);
      if (Second != NULL) FreeAlignedPages (Second, 1);
      break;
    }
    JumpLiveStage (98, "UFS READ ONLY SECTOR TEST");
    Status = Block->ReadBlocks (Block, Block->Media->MediaId, 0, 4096, First);
    ReportValue ("READ 4K STATUS", Status);
    if (!EFI_ERROR (Status)) {
      ReportValue ("SECTOR FIRST 8", *(UINT64 *)First);
      ReportValue ("SECTOR SIGNATURE", ((UINT8 *)First)[510] | (((UINT8 *)First)[511] << 8));
      Status = Block->ReadBlocks (Block, Block->Media->MediaId, 0, 4096, Second);
      ReportValue ("REPEAT READ STATUS", Status);
      if (!EFI_ERROR (Status)) {
        ReportValue ("REPEAT MATCH", CompareMem (First, Second, 4096) == 0);
      }
      Status = Block->ReadBlocks (Block, Block->Media->MediaId, 1, 4096, Second);
      ReportValue ("LBA1 READ STATUS", Status);
      if (!EFI_ERROR (Status)) {
        ReportValue ("LBA1 FIRST 8", *(UINT64 *)Second);
      }
    }
    FreeAlignedPages (First, 1);
    FreeAlignedPages (Second, 1);
  }
  if (Seen == 0) {
    ReportLine ("NO UFS BLOCK DEVICE FOUND");
  }
  FreePool (Handles);
}

STATIC
UINTN
ProtocolCount (EFI_GUID *Guid)
{
  EFI_HANDLE *Handles;
  UINTN Count;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, Guid, NULL, &Count, &Handles))) {
    return 0;
  }

  FreePool (Handles);
  return Count;
}

STATIC
UINT64
FreeMemoryBytes (VOID)
{
  UINTN Size;
  UINTN Key;
  UINTN DescriptorSize;
  UINT32 Version;
  EFI_MEMORY_DESCRIPTOR *Map;
  EFI_MEMORY_DESCRIPTOR *Entry;
  EFI_STATUS Status;
  UINTN Offset;
  UINT64 Total;

  Size = 0;
  Status = gBS->GetMemoryMap (&Size, NULL, &Key, &DescriptorSize, &Version);
  if (Status != EFI_BUFFER_TOO_SMALL || DescriptorSize == 0) {
    return 0;
  }

  Size += 8 * DescriptorSize;
  Map = AllocatePool (Size);
  if (Map == NULL) {
    return 0;
  }

  Status = gBS->GetMemoryMap (&Size, Map, &Key, &DescriptorSize, &Version);
  Total = 0;
  if (!EFI_ERROR (Status)) {
    for (Offset = 0; Offset < Size; Offset += DescriptorSize) {
      Entry = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Offset);
      if (Entry->Type == EfiConventionalMemory) {
        Total += EFI_PAGES_TO_SIZE (Entry->NumberOfPages);
      }
    }
  }

  FreePool (Map);
  return Total;
}

STATIC CONST struct {
  CHAR16 *Path;
  CONST CHAR8 *Check;
} mWinPeFiles[] = {
  { L"\\EFI\\Boot\\bootaa64.efi", "CHECK BOOTAA64 EFI" },
  { L"\\EFI\\Microsoft\\Boot\\BCD", "CHECK WINDOWS BCD" },
  { L"\\Boot\\boot.sdi", "CHECK BOOT SDI" },
  { L"\\sources\\boot.wim", "CHECK BOOT WIM" }
};

STATIC CONST CHAR8 *mWinPeStage = "WINPE SCAN PENDING";
STATIC EFI_STATUS mWinPeStatus = EFI_NOT_STARTED;
STATIC EFI_STATUS mWinPeLoadStatus = EFI_NOT_STARTED;
STATIC EFI_STATUS mWinPeStartStatus = EFI_NOT_STARTED;

STATIC EFI_STATUS
CheckArm64Loader (EFI_FILE_PROTOCOL *File, UINT64 FileSize)
{
  EFI_IMAGE_DOS_HEADER Dos;
  EFI_IMAGE_NT_HEADERS64 Pe;
  UINTN Size;
  UINTN HeaderBytes;
  UINT64 Offset;
  EFI_STATUS Status;

  Size = sizeof (Dos);
  Status = File->Read (File, &Size, &Dos);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (Size != sizeof (Dos)) {
    return EFI_LOAD_ERROR;
  }
  Offset = Dos.e_magic == EFI_IMAGE_DOS_SIGNATURE ? Dos.e_lfanew : 0;
  HeaderBytes = OFFSET_OF (EFI_IMAGE_NT_HEADERS64, OptionalHeader.Subsystem) +
                sizeof (Pe.OptionalHeader.Subsystem);
  if ((Offset > FileSize) || (HeaderBytes > FileSize - Offset)) {
    return EFI_LOAD_ERROR;
  }
  Status = File->SetPosition (File, Offset);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Size = HeaderBytes;
  Status = File->Read (File, &Size, &Pe);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if ((Size != HeaderBytes) || (Pe.Signature != EFI_IMAGE_NT_SIGNATURE) ||
      (Pe.FileHeader.SizeOfOptionalHeader < HeaderBytes - OFFSET_OF (EFI_IMAGE_NT_HEADERS64, OptionalHeader))) {
    return EFI_LOAD_ERROR;
  }
  if ((Pe.FileHeader.Machine != IMAGE_FILE_MACHINE_ARM64) ||
      (Pe.OptionalHeader.Magic != EFI_IMAGE_NT_OPTIONAL_HDR64_MAGIC) ||
      (Pe.OptionalHeader.Subsystem != EFI_IMAGE_SUBSYSTEM_EFI_APPLICATION)) {
    return EFI_UNSUPPORTED;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
CheckWinPeFiles (EFI_FILE_PROTOCOL *Root, UINTN *Matched)
{
  EFI_FILE_PROTOCOL *File;
  EFI_STATUS Status;
  UINTN Size;
  // FAT directory entries have at most 255 UTF-16 code units in the name.
  struct {
    EFI_FILE_INFO Info;
    CHAR16 NameSpace[255];
  } Entry;

  for (*Matched = 0; *Matched < ARRAY_SIZE (mWinPeFiles); (*Matched)++) {
    Status = Root->Open (Root, &File, mWinPeFiles[*Matched].Path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Size = sizeof (Entry);
    Status = File->GetInfo (File, &gEfiFileInfoGuid, &Size, &Entry);
    if (!EFI_ERROR (Status)) {
      if ((Size < SIZE_OF_EFI_FILE_INFO) || (Entry.Info.Size < SIZE_OF_EFI_FILE_INFO) ||
          (Entry.Info.Size > Size) || ((Entry.Info.Attribute & EFI_FILE_DIRECTORY) != 0) ||
          (Entry.Info.FileSize == 0)) {
        Status = EFI_LOAD_ERROR;
      } else if (*Matched == 0) {
        Status = CheckArm64Loader (File, Entry.Info.FileSize);
      }
    }
    File->Close (File);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }
  return EFI_SUCCESS;
}

STATIC BOOLEAN mTraceReads;
STATIC UINT64 mReads, mReadBytes, mReadMask, mLastLba, mExitLength, mFreeAtStart;
STATIC CHAR8 mExitText[73];

STATIC UINTN mWimHigh;
STATIC VOID
DisplayDetails (VOID)
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop = NULL;
  EFI_STATUS Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop);
  ReportValue ("CONSOLE GOP STATUS", Status);
  if (EFI_ERROR (Status) || !Gop || !Gop->Mode || !Gop->Mode->Info) return;
  EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info = Gop->Mode->Info;
  ReportValue ("CONSOLE FB BASE", Gop->Mode->FrameBufferBase);
  ReportValue ("CONSOLE FB SIZE", Gop->Mode->FrameBufferSize);
  ReportValue ("CONSOLE FORMAT", Info->PixelFormat);
  ReportValue ("CONSOLE WIDTH", Info->HorizontalResolution);
  ReportValue ("CONSOLE HEIGHT", Info->VerticalResolution);
  ReportValue ("CONSOLE STRIDE", Info->PixelsPerScanLine);
}

STATIC VOID
BootWinPeVolume (EFI_HANDLE Volume)
{
  EFI_DEVICE_PATH_PROTOCOL *Path;
  EFI_LOADED_IMAGE_PROTOCOL *Loaded;
  EFI_LOADED_IMAGE_PROTOCOL *Remaining;
  EFI_HANDLE Image;
  EFI_HANDLE *LiveImages;
  UINTN Count;
  UINTN Index;
  CHAR16 *ExitData;
  UINTN ExitDataSize;

  mWinPeStage = "WINPE FILE DEVICE PATH";
  Path = FileDevicePath (Volume, mWinPeFiles[0].Path);
  if (Path == NULL) {
    mWinPeStatus = EFI_OUT_OF_RESOURCES;
    return;
  }

  mWinPeStage = "WINPE READY TO BOOT";
  mWinPeStatus = EfiEventGroupSignal (&gEfiEventPreReadyToBootGuid);
  if (EFI_ERROR (mWinPeStatus)) {
    FreePool (Path);
    return;
  }
  EfiSignalEventReadyToBoot ();

  // Load by the full volume/file device path. DXE applies its image policy
  // and supplies the child's device handle for subsequent BCD and WIM reads.
  mWinPeStage = "WINPE LOADIMAGE";
  Image = NULL;
  mWinPeLoadStatus = gBS->LoadImage (TRUE, gImageHandle, Path, NULL, 0, &Image);
  FreePool (Path);
  mWinPeStatus = mWinPeLoadStatus;
  if (EFI_ERROR (mWinPeLoadStatus)) {
    if ((mWinPeLoadStatus == EFI_SECURITY_VIOLATION) && (Image != NULL)) {
      gBS->UnloadImage (Image);
    }
    return;
  }

  mWinPeStage = "WINPE LOADED APPLICATION";
  mWinPeStatus = gBS->HandleProtocol (Image, &gEfiLoadedImageProtocolGuid, (VOID **)&Loaded);
  if (!EFI_ERROR (mWinPeStatus) && ((Loaded->DeviceHandle != Volume) || (Loaded->ImageCodeType != EfiLoaderCode))) {
    mWinPeStatus = EFI_UNSUPPORTED;
  }
  if (EFI_ERROR (mWinPeStatus)) {
    gBS->UnloadImage (Image);
    return;
  }

  ReportLine ("STARTING ARM64 WINDOWS BOOT MANAGER");
  JumpLiveStage (99, "STARTING ARM64 WINDOWS BOOT MANAGER");
  ExitData = NULL;
  ExitDataSize = 0;
  mFreeAtStart = FreeMemoryBytes ();
  // End firmware diagnostics before the Windows application owns the display.
  if (mReportGop && mReportGop->Mode && mReportGop->Mode->Info) {
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL Black = {0,0,0,0};
    mReportGop->Blt (mReportGop, &Black, EfiBltVideoFill, 0, 0, 0, 0,
      mReportGop->Mode->Info->HorizontalResolution, mReportGop->Mode->Info->VerticalResolution, 0);
  }
  mTraceReads = TRUE;
  mWinPeStartStatus = gBS->StartImage (Image, &ExitDataSize, &ExitData);
  mTraceReads = FALSE;
  JumpLiveStage (90, "WINDOWS RETURNED TO UEFI");

  mExitLength = ExitDataSize;
  if (ExitData != NULL) {
    for (Index = 0; Index < 72 && Index < ExitDataSize / 2 && ExitData[Index]; Index++) {
      mExitText[Index] = (ExitData[Index] >= 32 && ExitData[Index] < 127) ? (CHAR8)ExitData[Index] : '.';
    }
  }
  mWinPeStage = "WINPE STARTIMAGE RETURNED";
  mWinPeStatus = mWinPeStartStatus;
  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  if (ExitData != NULL) {
    FreePool (ExitData);
  }
  // DXE unloads applications on exit. An error before entry can leave
  // the child loaded, so only query handles still in the protocol database.
  if (EFI_ERROR (mWinPeStartStatus) &&
      !EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid,
                                           NULL, &Count, &LiveImages))) {
    for (Index = 0; Index < Count; Index++) {
      if ((LiveImages[Index] == Image) &&
          !EFI_ERROR (gBS->HandleProtocol (LiveImages[Index], &gEfiLoadedImageProtocolGuid,
                                           (VOID **)&Remaining)) && (Remaining == Loaded)) {
        gBS->UnloadImage (LiveImages[Index]);
        break;
      }
    }
    FreePool (LiveImages);
  }
}

STATIC CONST UINT8 mHead[] = {
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x02, 0x00, 0xee, 0x14, 0x36, 0x5e, 0x01, 0x00, 0x00, 0x00, 0xff, 0x0f, 0x17, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55, 0xaa,
  0x45, 0x46, 0x49, 0x20, 0x50, 0x41, 0x52, 0x54, 0x00, 0x00, 0x01, 0x00, 0x5c, 0x00, 0x00, 0x00,
  0x99, 0x75, 0x26, 0x70, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0xff, 0x0f, 0x17, 0x00, 0x00, 0x00, 0x00, 0x00, 0x22, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0xde, 0x0f, 0x17, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf3, 0xfd, 0xfc, 0xb2, 0xc0, 0x19, 0x9c, 0x4c,
  0x87, 0x4c, 0xc0, 0xe2, 0xf3, 0x13, 0x52, 0x9f, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x80, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x6a, 0x4b, 0x3f, 0x75, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b,
  0x73, 0x77, 0xd1, 0xe9, 0x77, 0xe9, 0x12, 0x4d, 0xa8, 0x24, 0xd8, 0xa3, 0x02, 0x72, 0xca, 0xbc,
  0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0x07, 0x17, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x53, 0x00, 0x45, 0x00, 0x54, 0x00, 0x55, 0x00,
  0x50, 0x00, 0x50, 0x00, 0x45, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};
STATIC CONST UINT8 mTail[] = {
  0x45, 0x46, 0x49, 0x20, 0x50, 0x41, 0x52, 0x54, 0x00, 0x00, 0x01, 0x00, 0x5c, 0x00, 0x00, 0x00,
  0x43, 0x41, 0xf0, 0x73, 0x00, 0x00, 0x00, 0x00, 0xff, 0x0f, 0x17, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x22, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0xde, 0x0f, 0x17, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf3, 0xfd, 0xfc, 0xb2, 0xc0, 0x19, 0x9c, 0x4c,
  0x87, 0x4c, 0xc0, 0xe2, 0xf3, 0x13, 0x52, 0x9f, 0xdf, 0x0f, 0x17, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x80, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x6a, 0x4b, 0x3f, 0x75,
};
#define PE_FIRST 2048U
#define PE_END (737U * 2048U)
#define PE_TOTAL (738U * 2048U)
STATIC EFI_STATUS
ReadVirtualDisk (UINTN Lba, UINTN Blocks, UINT8 *Dst)
{
  UINTN Count;
  EFI_STATUS Status;
  if (Lba >= PE_TOTAL || Blocks > PE_TOTAL - Lba) return EFI_INVALID_PARAMETER;
  if (mTraceReads) {

    mReads++;
    mReadBytes += Blocks * 512;
    mLastLba = Lba;
    // mshowfat extents for the SHA-256 pinned FAT32 payload.
    if (Lba < 2048+2976+4902*8 && Lba+Blocks > 2048+2976+4898*8) mReadMask |= BIT0;
    if (Lba < 2048+2976+10021*8 && Lba+Blocks > 2048+2976+9247*8) mReadMask |= BIT1;
    if (Lba < 2048+2976+180959*8 && Lba+Blocks > 2048+2976+10022*8) mReadMask |= BIT2;
    if (Lba < 2048+2976+180959*8 && Lba+Blocks > 2048+2976+10022*8) {
      UINTN High = MIN (Lba + Blocks, 2048+2976+180959*8) - (2048+2976+10022*8);
      if (High > mWimHigh) mWimHigh = High;
    }
  }
  while (Blocks != 0) {
    if (Lba >= PE_FIRST && Lba < PE_END) {
      Count = MIN (Blocks, PE_END - Lba);
      Status = PeRead ((Lba - PE_FIRST) * 512, Count * 512, Dst);
      if (EFI_ERROR (Status)) return Status;
      for (UINTN I = 0; I <= 6; I += 6) {
        if (Lba <= PE_FIRST + I && PE_FIRST + I < Lba + Count) {
          UINT32 Hidden = PE_FIRST;
          CopyMem (Dst + (PE_FIRST + I - Lba) * 512 + 28, &Hidden, 4);
        }
      }
    } else {
      Count = 1;
      ZeroMem (Dst, 512);
      if (Lba < 2) CopyMem (Dst, mHead + Lba * 512, 512);
      if (Lba == 2 || Lba == PE_TOTAL - 33) CopyMem (Dst, mHead + 1024, 128);
      if (Lba == PE_TOTAL - 1) CopyMem (Dst, mTail, sizeof (mTail));
    }
    Blocks -= Count;
    Lba += Count;
    Dst += Count * 512;
  }
  return EFI_SUCCESS;
}

STATIC EFI_BLOCK_IO_MEDIA mMedia;
STATIC EFI_HANDLE mHandle;
STATIC struct {
  VENDOR_DEVICE_PATH Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} mPath = {
  {{HARDWARE_DEVICE_PATH, HW_VENDOR_DP, {sizeof (VENDOR_DEVICE_PATH), 0}},
   {0x45bc3bed, 0x4974, 0x426c, {0x8a, 0x37, 0x61, 0xd8, 0xa7, 0xc6, 0xb3, 0x02}}},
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

  return ReadVirtualDisk ((UINTN)Lba, (UINTN)Blocks, Buffer);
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


STATIC VOID
ReportAcpi (VOID)
{
  EFI_ACPI_6_3_ROOT_SYSTEM_DESCRIPTION_POINTER *Rsdp = NULL;
  EFI_ACPI_DESCRIPTION_HEADER *Xsdt;
  EFI_ACPI_DESCRIPTION_HEADER *Table;
  UINTN I;
  UINT64 Address;
  UINT32 Mask = 0;
  EFI_STATUS St = EfiGetSystemConfigurationTable (&gEfiAcpiTableGuid, (VOID **)&Rsdp);
  ReportValue ("ACPI RSDP STATUS", St);
  if (EFI_ERROR (St) || !Rsdp || Rsdp->Revision < 2 || !Rsdp->XsdtAddress ||
      CalculateSum8 ((UINT8 *)Rsdp, sizeof (*Rsdp))) return;
  Xsdt = (VOID *)(UINTN)Rsdp->XsdtAddress;
  if (Xsdt->Signature != SIGNATURE_32 ('X','S','D','T') || Xsdt->Length < sizeof (*Xsdt) ||
      Xsdt->Length > 4096 || CalculateSum8 ((UINT8 *)Xsdt, Xsdt->Length)) return;
  for (I = sizeof (*Xsdt); I + 8 <= Xsdt->Length; I += 8) {
    CopyMem (&Address, (UINT8 *)Xsdt + I, 8);
    Table = (VOID *)(UINTN)Address;
    if (!Table || Table->Length < sizeof (*Table) || Table->Length > 65536 ||
        CalculateSum8 ((UINT8 *)Table, Table->Length)) continue;
    if (Table->Signature == SIGNATURE_32 ('F','A','C','P') && Table->Length >= 148) {
      Mask |= BIT0;
      CopyMem (&Address, (UINT8 *)Table + 140, 8);
      Table = (VOID *)(UINTN)Address;
      if (Table && Table->Signature == SIGNATURE_32 ('D','S','D','T') &&
          Table->Length >= sizeof (*Table) && Table->Length <= 65536 &&
          !CalculateSum8 ((UINT8 *)Table, Table->Length)) Mask |= BIT1;
    } else if (Table->Signature == SIGNATURE_32 ('A','P','I','C')) Mask |= BIT2;
    else if (Table->Signature == SIGNATURE_32 ('G','T','D','T')) Mask |= BIT3;
  }
  ReportValue ("ACPI FADT DSDT MADT GTDT MASK", Mask);
}

STATIC VOID
PeMount (VOID)
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL *Root;
  UINTN Matched;
  mMedia.MediaId = 1;
  mMedia.MediaPresent = TRUE;
  mMedia.ReadOnly = TRUE;
  mMedia.BlockSize = 512;
  mMedia.LastBlock = PE_TOTAL - 1;
  mWinPeStage = "PE RAM DISK INSTALL";
  mWinPeStatus = gBS->InstallMultipleProtocolInterfaces (&mHandle,
    &gEfiDevicePathProtocolGuid, &mPath, &gEfiBlockIoProtocolGuid, &mBlock, NULL);
  if (EFI_ERROR (mWinPeStatus)) return;
  mWinPeStage = "PE RAM DISK CONNECT";
  mWinPeStatus = gBS->ConnectController (mHandle, NULL, NULL, TRUE);
  if (EFI_ERROR (mWinPeStatus)) return;
  EFI_HANDLE *List = NULL;
  EFI_HANDLE Volume = NULL;
  UINTN Count = 0;
  mWinPeStage = "PE GPT ESP DISCOVERY";
  mWinPeStatus = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &List);
  if (EFI_ERROR (mWinPeStatus)) return;
  for (UINTN I = 0; I < Count; I++) {
    EFI_DEVICE_PATH_PROTOCOL *Path = DevicePathFromHandle (List[I]);
    if (!Path || GetDevicePathSize (Path) < sizeof (mPath) + sizeof (HARDDRIVE_DEVICE_PATH) ||
        CompareMem (Path, &mPath, sizeof (VENDOR_DEVICE_PATH))) continue;
    HARDDRIVE_DEVICE_PATH *Part = (HARDDRIVE_DEVICE_PATH *)NextDevicePathNode (Path);
    if (DevicePathType (&Part->Header) == MEDIA_DEVICE_PATH &&
        DevicePathSubType (&Part->Header) == MEDIA_HARDDRIVE_DP &&
        Part->PartitionStart == PE_FIRST && Part->PartitionSize == PE_END - PE_FIRST &&
        !CompareMem (Part->Signature, mHead + 1040, 16)) {
      Volume = List[I];
      break;
    }
  }
  FreePool (List);
  if (Volume == NULL) {
    mWinPeStatus = EFI_NOT_FOUND;
    return;
  }
  mWinPeStage = "PE FAT MOUNT";
  mWinPeStatus = gBS->HandleProtocol (Volume, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  if (EFI_ERROR (mWinPeStatus)) return;
  mWinPeStatus = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (mWinPeStatus)) return;
  mWinPeStatus = CheckWinPeFiles (Root, &Matched);
  Root->Close (Root);
  if (EFI_ERROR (mWinPeStatus)) {
    mWinPeStage = mWinPeFiles[Matched].Check;
    return;
  }
  BootWinPeVolume (Volume);
}

STATIC VOID
TryBootWinPe (VOID)
{
  EFI_HANDLE *Handles;
  EFI_HANDLE Candidate;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL *Root;
  EFI_STATUS Status;
  UINTN Count;
  UINTN Index;
  UINTN Matched;
  UINTN BestMatch;
  BOOLEAN HaveFileResult;

  BestMatch = 0;
  HaveFileResult = FALSE;
  Candidate = NULL;
  mWinPeStage = "WINPE NO UFS FILESYSTEM";
  mWinPeStatus = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
                                          NULL, &Count, &Handles);
  if (EFI_ERROR (mWinPeStatus)) {
    return;
  }
  mWinPeStatus = EFI_NOT_FOUND;
  for (Index = 0; Index < Count; Index++) {
    if (!IsUfsDisk (Handles[Index])) {
      continue;
    }
    Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (!EFI_ERROR (Status)) {
      Status = Fs->OpenVolume (Fs, &Root);
    }
    if (EFI_ERROR (Status)) {
      if (!HaveFileResult) {
        mWinPeStage = "WINPE OPEN UFS VOLUME";
        mWinPeStatus = Status;
      }
      continue;
    }

    Status = CheckWinPeFiles (Root, &Matched);
    Root->Close (Root);
    if (!EFI_ERROR (Status)) {
      Candidate = Handles[Index];
      break;
    }
    if (!HaveFileResult || (Matched > BestMatch) ||
        ((Matched == BestMatch) && (mWinPeStatus == EFI_NOT_FOUND))) {
      HaveFileResult = TRUE;
      BestMatch = Matched;
      mWinPeStage = mWinPeFiles[Matched].Check;
      mWinPeStatus = Status;
    }
  }
  FreePool (Handles);
  if (Candidate != NULL) {
    BootWinPeVolume (Candidate);
  }
}

VOID EFIAPI DeviceBootManagerUnableToBoot (VOID);

EFI_HANDLE
EFIAPI
DeviceBootManagerBeforeConsole (EFI_DEVICE_PATH_PROTOCOL **DevicePath,
                               BDS_CONSOLE_CONNECT_ENTRY **PlatformConsoles)
{
  return NULL;
}

EFI_DEVICE_PATH_PROTOCOL **
EFIAPI
DeviceBootManagerAfterConsole (VOID)
{
  EFI_HANDLE *Handles;
  UINTN Count;
  UINTN Index;

  CAMELLIA_UFS_INFO *Info;
  EFI_STATUS Status;

  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&mReportGop))) {
    mReportRow = AllocatePool (mReportGop->Mode->Info->HorizontalResolution * sizeof (*mReportRow));
    mY = 210;
    ReportLine ("CAMELLIA UFS LINK BRINGUP");
    ReportLine ("LINUX POWER PINNING COMPLETED");
    ReportLine ("UFS CONTROLLER CONNECT NEXT");
  }
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEdkiiUfsHostControllerProtocolGuid,
                                          NULL, &Count, &Handles))) {
    for (Index = 0; Index < Count; Index++) {
      Status = gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &mUfsInfoGuid, (VOID **)&Info))) {
        Info->ConnectStatus = Status;
      }
    }
    FreePool (Handles);
  }

  // Bind partition and FAT drivers before looking for Windows media on UFS.
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid,
                                          NULL, &Count, &Handles)))
  {
    for (Index = 0; Index < Count; Index++) {
      gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
    }

    FreePool (Handles);
  }

  TryBootWinPe ();
  DeviceBootManagerUnableToBoot ();
  return NULL;
}

EFI_DEVICE_PATH_PROTOCOL **
EFIAPI
DeviceBootManagerOnDemandConInConnect (VOID)
{
  return NULL;
}

VOID
EFIAPI
DeviceBootManagerProcessBootCompletion (EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
}

EFI_STATUS
EFIAPI
DeviceBootManagerPriorityBoot (EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  return EFI_NOT_FOUND;
}

VOID
EFIAPI
DeviceBootManagerBdsEntry (VOID)
{
}

VOID
EFIAPI
DeviceBootManagerUnableToBoot (VOID)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Dark = {0x0C, 0x0C, 0x0C, 0};
  UINTN Width;

  CONST UINT8 *Handoff = (CONST UINT8 *)(UINTN)USB_HANDOFF_BASE;
  BOOLEAN UsbReady;
  BOOLEAN UsbClockOn;

  UsbReady = (CompareMem (Handoff, "CAMELLIA-USB-HO1", 16) == 0) &&
             (ReadUnaligned32 ((CONST UINT32 *)(Handoff + 16)) == USB_HANDOFF_READY) &&
             (CompareMem (Handoff + 20, "MUSB-EP0-V01", 12) == 0);
  if (mReportRow != NULL) {
    FreePool (mReportRow);
    mReportRow = NULL;
  }
  if (!EFI_ERROR (gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&mReportGop))) {
    Width = mReportGop->Mode->Info->HorizontalResolution;
    mReportRow = AllocatePool (Width * sizeof (*mReportRow));
    mReportGop->Blt (mReportGop, &Dark, EfiBltVideoFill, 0, 0, 0, 0,
      Width, mReportGop->Mode->Info->VerticalResolution, 0);
  }

  mY = 210;
  mUsbLength = 0;
  mUsbOverflow = FALSE;
  ReportLine ("CAMELLIA BOOT DEVICE REPORT");
  ReportLine ("UFS LINK HANDOFF");
  ReportValue (mWinPeStage, mWinPeStatus);
  if (mWinPeLoadStatus != EFI_NOT_STARTED) {
    ReportValue ("EFI LOADIMAGE STATUS", mWinPeLoadStatus);
    ReportValue ("EFI STARTIMAGE STATUS", mWinPeStartStatus);
  }
  ReportValue ("BLOCK DEVICES", ProtocolCount (&gEfiBlockIoProtocolGuid));
  ReportValue ("FILESYSTEMS", ProtocolCount (&gEfiSimpleFileSystemProtocolGuid));
  ReportValue ("FREE MEMORY BYTES", FreeMemoryBytes ());
  ReportAcpi ();
  UINT64 CpuId, Freq, Start, Stop, Midr, Level;
  __asm__ __volatile__ ("mrs %0, mpidr_el1" : "=r" (CpuId));
  __asm__ __volatile__ ("mrs %0, midr_el1" : "=r" (Midr));
  __asm__ __volatile__ ("mrs %0, CurrentEL" : "=r" (Level));
  __asm__ __volatile__ ("mrs %0, cntfrq_el0" : "=r" (Freq));
  __asm__ __volatile__ ("isb; mrs %0, cntpct_el0" : "=r" (Start));
  gBS->Stall (10000);
  __asm__ __volatile__ ("isb; mrs %0, cntpct_el0" : "=r" (Stop));
  ReportValue ("BOOT MPIDR", CpuId);
  ReportValue ("BOOT MIDR", Midr);
  ReportValue ("BOOT EL", Level >> 2);
  ReportValue ("CNTFRQ", Freq);
  ReportValue ("TICKS 10MS", Stop - Start);
  ReportValue ("GICR0 TYPER", MmioRead64 (0x0C040008));
  ReportValue ("GICD TYPER", MmioRead32 (0x0C000004));
  DisplayDetails ();
  if (mReportGop && mReportGop->Mode && mReportGop->Mode->Info) {
    ReportValue ("GOP PIXEL FORMAT", mReportGop->Mode->Info->PixelFormat);
    ReportValue ("GOP FB SIZE", mReportGop->Mode->FrameBufferSize);
    ReportValue ("FB RUN COUNT", *(CONST volatile UINT32 *)(UINTN)0xA4000114ULL);
  }
  ReportUfsInfo ();
  ReportUfsDisks ();
  // The MUSB bus clock is downstream of usb_sel. The live Linux handshake
  // validated the selected parent. Require both gates to still be enabled.
  UsbClockOn = UsbReady && ((MmioRead32 (INFRA_USB_CLOCK_STATUS) & BIT1) == 0) &&
               ((MmioRead32 (TOP_USB_CLOCK_CONFIG) & BIT31) == 0);
  ReportLine (UsbReady ? (UsbClockOn ? "USB HANDOFF READY" : "USB CLOCK OFF") : "USB PREBOOT OFFLINE");
  if (UsbReady) {
    CONST volatile UINT8 *Map = (CONST volatile UINT8 *)(UINTN)(USB_HANDOFF_BASE + 32);
    UINTN N;
    // MAP512 is informational only. Ignore malformed or unterminated data.
    for (N = 0; N < 4064 && Map[N] != 0; ++N) {
      if ((Map[N] < 32 && Map[N] != 10) || Map[N] > 126) break;
    }
    if (N >= 7 && N < 4064 && Map[N] == 0 && Map[N-1] == 10 &&
        CompareMem ((CONST VOID *)(UINTN)Map, "MAP512\n", 7) == 0 &&
        N + mUsbLength + 32 < sizeof (mUsbReport)) {
      CopyMem (mUsbReport + mUsbLength, (CONST VOID *)(UINTN)Map, N);
      mUsbLength += N;
    }
  }
  ReportLine ("REPORT COMPLETE");
  if (UsbClockOn && !mUsbOverflow) {
    JumpLiveStage (99, "USB REPORT READY");
    if (CamelliaUsbServeReport (mUsbReport, mUsbLength)) {
      JumpLiveStage (99, "USB PE VERIFIED MOUNTING FAT");
      PeMount ();
      mY = 210;
      mUsbLength = 0;
      ReportLine ("CAMELLIA BOOT DEVICE REPORT");
      ReportValue (mWinPeStage, mWinPeStatus);
      ReportValue ("EFI LOADIMAGE STATUS", mWinPeLoadStatus);
      ReportValue ("EFI STARTIMAGE STATUS", mWinPeStartStatus);
      ReportValue ("FREE BEFORE START", mFreeAtStart);
      ReportValue ("PE BLOCK READS", mReads);
      ReportValue ("PE READ BYTES", mReadBytes);
      ReportValue ("PE LAST LBA", mLastLba);
      ReportValue ("BCD SDI WIM READ MASK", mReadMask);
      ReportValue ("WIM HIGH SECTOR", mWimHigh);
      ReportValue ("EXIT DATA BYTES", mExitLength);
      if (mExitText[0]) ReportLine (mExitText);
      ReportLine ("REPORT COMPLETE");
      CamelliaUsbServeReport (mUsbReport, mUsbLength);
    }
    JumpLiveStage (99, "USB CONTROLLER OFFLINE");
  } else if (UsbReady && !UsbClockOn) {
    JumpLiveStage (99, "USB CLOCK OFF");
  } else {
    JumpLiveStage (99, mUsbOverflow ? "USB REPORT TOO LONG" : "USB PREBOOT OFFLINE");
  }
  for (;;) {
    CpuPause ();
  }
}
