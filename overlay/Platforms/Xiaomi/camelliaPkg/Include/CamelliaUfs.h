// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef CAMELLIA_UFS_H
#define CAMELLIA_UFS_H

#define CAMELLIA_UFS_INFO_GUID \
  {0x98997c40, 0x15d2, 0x4f06, {0xa1, 0xdc, 0xb7, 0x48, 0xf5, 0x1a, 0xde, 0x32}}

typedef struct {
  UINT32 Cap;
  UINT32 Version;
  UINT32 Hcs;
  UINT32 Hce;
  UINT32 Phases;
  UINT32 Commands;
  UINT32 LastIs;
  UINT32 LastOcs;
  UINT64 ResetAssert;
  UINT64 ResetRelease;
  UINT64 ConnectStatus;
  UINT32 UicCommands;
  UINT32 UicOpcode;
  UINT32 UicArg1;
  UINT32 UicArg2;
  UINT32 UicArg3;
  UINT32 LinkEntryIs;
  UINT32 UicFirstErrorIs;
  UINT32 UicFirstErrorOpcode;
  UINT32 UicFirstErrorArg2;
  UINT32 UicFirstErrorHcs;
  UINT32 UicErrorPa;
  UINT32 UicErrorDl;
  UINT32 UicErrorN;
  UINT32 UicErrorT;
  UINT32 UicErrorDme;
  UINT32 LinkAttempts;
  UINT32 LinkResults[3];
  UINT32 LinkHcs[3];
  UINT32 LinkDl[3];
  UINT32 PreLinkRuns;
  UINT32 PreLinkStep;
  UINT32 PreLinkDone[3];
  UINT64 PreLinkOverallStatus;
  UINT64 PreLinkStatus[3][4];
  UINT32 PreLinkArg2[3][4];
  UINT32 PreLinkArg3[3][4];
  UINT32 SavePowerBefore[3];
  UINT32 SavePowerRequested[3];
  UINT32 RefClkInherited;
  UINT32 RefClkPostReset;
  UINT32 RefClkRuns;
  UINT32 RefClkBefore[3];
  UINT32 RefClkAfter[3];
  UINT32 RefClkPolls[3];
  UINT64 RefClkStatus;
  UINT64 RefClkPreSmc[3];
  UINT32 InheritedHciValid;
  UINT32 InheritedHci[7];
  UINT32 ScrambleRuns;
  UINT32 ScrambleBefore[3];
  UINT32 ScrambleAfter[3];
  UINT64 ScrambleOverallStatus;
  UINT64 ScrambleStatus[3][3];
  UINT32 ScrambleArg2[3][3];
  UINT32 ScrambleChangedMask;
  UINT64 TakeoverStatus;
  UINT32 TakeoverTrDbr;
  UINT32 TakeoverTmDbr;
  UINT64 LccStatus;
  UINT32 LccArg2;
} CAMELLIA_UFS_INFO;

#endif
