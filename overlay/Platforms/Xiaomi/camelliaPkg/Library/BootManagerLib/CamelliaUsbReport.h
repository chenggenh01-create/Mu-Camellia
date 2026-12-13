// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Uefi.h>

#define CAMELLIA_USB_REPORT_LIMIT  16384U

// Call at the terminal diagnostic screen, with a stable ASCII snapshot and
// only after verifying Linux handed off a powered, device-mode MT6833 UDC.
BOOLEAN
CamelliaUsbServeReport (IN CONST CHAR8 *Report, IN UINTN Length);

EFI_STATUS PeRead (UINTN Off, UINTN Size, UINT8 *Buffer);
