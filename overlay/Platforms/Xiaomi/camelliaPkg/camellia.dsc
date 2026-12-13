# SPDX-License-Identifier: BSD-2-Clause-Patent
[Defines]
  PLATFORM_NAME                  = camellia
  PLATFORM_GUID                  = 65A019D1-94F9-4887-B03B-C7B9C3C62D3A
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/camelliaPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = camelliaPkg/camellia.fdf
  USE_PHYSICAL_TIMER             = 1

!include SiliciumPkg/SiliciumPkg.dsc.inc

[BuildOptions]
  *_*_AARCH64_CC_FLAGS = -DCAMELLIA_HOTJUMP_PROGRESS
  *_CLANGPDB_AARCH64_PP_FLAGS = -DCAMELLIA_HOTJUMP_PROGRESS

[PcdsFixedAtBuild]
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x40000000
  gArmTokenSpaceGuid.PcdSystemMemorySize|0x4000000
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0xA0200000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000
  gArmPlatformTokenSpaceGuid.PcdCoreCount|1
  gArmPlatformTokenSpaceGuid.PcdClusterCount|1
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x0C000000
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x0C040000
  gArmTokenSpaceGuid.PcdArmArchTimerSecIntrNum|29
  gArmTokenSpaceGuid.PcdArmArchTimerIntrNum|30
  gArmTokenSpaceGuid.PcdArmArchTimerVirtIntrNum|27
  gArmTokenSpaceGuid.PcdArmArchTimerHypIntrNum|26
  gSiliciumPkgTokenSpaceGuid.PcdTimerFreqOverwrite|13000000
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Xiaomi"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Redmi Note 10 5G"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"camellia"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosProcessorPartNumber|"MT6833"

[LibraryClasses]
  UefiScsiLib|MdePkg/Library/UefiScsiLib/UefiScsiLib.inf
  DeviceBootManagerLib|camelliaPkg/Library/BootManagerLib/CamelliaBootManagerLib.inf
  PlatformSecLib|camelliaPkg/Library/HotJumpSecLib/HotJumpSecLib.inf
  MemoryMapLib|camelliaPkg/Library/MemoryMapLib/MemoryMapLib.inf
  SerialPortLib|camelliaPkg/Library/UartSerialPortLib/UartSerialPortLib.inf

[LibraryClasses.common.SEC]
  ArmMmuLib|UefiCpuPkg/Library/ArmMmuLib/ArmMmuCamelliaSecLib.inf

[Components]
  camelliaPkg/Drivers/JumpProgressDxe/JumpProgressDxe.inf
  camelliaPkg/Drivers/JumpGopDxe/JumpGopDxe.inf
  camelliaPkg/Drivers/JumpPayloadDxe/JumpPayloadDxe.inf

  camelliaPkg/Drivers/MtkUfsHcDxe/MtkUfsHcDxe.inf
  MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiBusDxe/ScsiBusDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiDiskDxe/ScsiDiskDxe.inf
