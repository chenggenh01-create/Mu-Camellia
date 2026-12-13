// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef CAMELLIA_JUMP_LIVE_STATUS_H
#define CAMELLIA_JUMP_LIVE_STATUS_H
#include <Base.h>
#include <Library/BaseLib.h>
#include "JumpProgress.h"

STATIC CONST UINT8 mJumpLiveFont[36][7] = {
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
JumpLiveGlyph (
  IN CHAR8  Character,
  IN UINTN  Row
  )
{
  if ((Character >= 'a') && (Character <= 'z')) {
    Character -= 'a' - 'A';
  }

  if ((Character >= '0') && (Character <= '9')) {
    return mJumpLiveFont[Character - '0'][Row];
  }

  if ((Character >= 'A') && (Character <= 'Z')) {
    return mJumpLiveFont[10 + Character - 'A'][Row];
  }

  return 0;
}

typedef struct {
  UINT64 Magic;
  UINT64 Base;
  UINT32 Width;
  UINT32 Height;
  UINT32 Pitch;
  UINT32 Depth;
} JUMP_LIVE_FB_INFO;

// SEC and DXE use the same first-run limit for reservation, mapping and drawing.
STATIC
VOID
JumpLiveStage (
  IN UINT32       Stage,
  IN CONST CHAR8  *Label
  )
{
  CONST JUMP_LIVE_FB_INFO *Info;
  UINT64                  Page;
  UINT64                  El;
  UINT64                  Sctlr;
  UINTN                   Bytes;
  UINTN                   Rows;
  UINTN                   CodeScale;
  UINTN                   CaptionScale;
  UINTN                   CodeY;
  UINTN                   CaptionY;
  UINTN                   CaptionLength;
  UINTN                   Scale;
  UINTN                   TextY;
  UINTN                   StartX;
  UINTN                   Row;
  UINTN                   Column;
  UINTN                   Character;
  UINTN                   GlyphColumn;
  UINTN                   Length;
  CONST CHAR8            *Text;
  UINT32                  Color;
  volatile UINT32        *Pixels;
  CHAR8                   Code[4];
  CHAR8                   Caption[48];

  // Quiet Windows handoff: DXE core exit milestones must not touch scanout.
  if (Stage >= 91 && Stage <= 93) return;
  Page = GetJumpProgressPage (&Bytes);
  Info = (CONST JUMP_LIVE_FB_INFO *)(UINTN)0xA4000000ULL;
  if ((Page == 0) || (Bytes > 0x200000000ULL - Page) ||
      (Info->Magic != 0x3130424649464555ULL) || (Info->Depth != 32) ||
      (Info->Width < 320) || (Info->Width > 2048) ||
      (Info->Pitch < (UINT64)Info->Width * 4) || (Info->Pitch > 16384) ||
      ((Info->Pitch & 3) != 0) ||
      ((Page < 0x44000000ULL) && (Page + Bytes > 0x40280000ULL)) ||
      ((Page < 0xA0240000ULL) && (Page + Bytes > 0xA0000000ULL)) ||
      ((Page < 0xA4001000ULL) && (Page + Bytes > 0xA4000000ULL)))
  {
    return;
  }

  Rows = MIN (176U, MIN ((UINTN)Info->Height, Bytes / Info->Pitch));
  if (Rows < 7) {
    return;
  }

  // Prefer a 42-pixel stage code below the camera and a 21-pixel caption.
  if (Rows >= 176) {
    CodeScale = 6;
    CaptionScale = 3;
    CodeY = 96;
    CaptionY = 148;
  } else if (Rows >= 80) {
    CodeScale = 6;
    CaptionScale = 3;
    CodeY = 4;
    CaptionY = 54;
  } else if (Rows >= 56) {
    CodeScale = 4;
    CaptionScale = 2;
    CodeY = 2;
    CaptionY = 38;
  } else if (Rows >= 28) {
    CodeScale = 3;
    CaptionScale = 0;
    CodeY = 3;
    CaptionY = 0;
  } else if (Rows >= 18) {
    CodeScale = 2;
    CaptionScale = 0;
    CodeY = 2;
    CaptionY = 0;
  } else {
    CodeScale = 1;
    CaptionScale = 0;
    CodeY = 0;
    CaptionY = 0;
  }

  __asm__ __volatile__ ("mrs %0, CurrentEL" : "=r" (El));
  if (El == 8) {
    __asm__ __volatile__ ("mrs %0, SCTLR_EL2" : "=r" (Sctlr));
  } else {
    __asm__ __volatile__ ("mrs %0, SCTLR_EL1" : "=r" (Sctlr));
  }

  Code[0] = 'S';
  Code[1] = '0' + (Stage / 10) % 10;
  Code[2] = '0' + Stage % 10;
  Code[3] = '\0';
  Caption[0] = 'M';
  Caption[1] = (Sctlr & 1) != 0 ? '1' : '0';
  Caption[2] = ' ';
  Caption[3] = 'C';
  Caption[4] = (Sctlr & 4) != 0 ? '1' : '0';
  Caption[5] = ' ';
  CaptionLength = 6;
  while ((*Label != '\0') && (CaptionLength < sizeof (Caption) - 1)) {
    Caption[CaptionLength++] = *Label++;
  }

  Caption[CaptionLength] = '\0';
  for (Row = 0; Row < Rows; Row++) {
    Text = NULL;
    Scale = 1;
    TextY = 0;
    Length = 0;
    if ((Row >= CodeY) && (Row < CodeY + 7 * CodeScale)) {
      Text = Code;
      Scale = CodeScale;
      TextY = CodeY;
      Length = 3;
    } else if ((CaptionScale != 0) && (Row >= CaptionY) &&
               (Row < CaptionY + 7 * CaptionScale))
    {
      Text = Caption;
      Scale = CaptionScale;
      TextY = CaptionY;
      Length = CaptionLength;
    }

    Length = MIN (Length, Info->Width / (6 * Scale));
    StartX = (Info->Width - Length * 6 * Scale) / 2;
    Pixels = (volatile UINT32 *)(UINTN)(Page + Row * Info->Pitch);
    for (Column = 0; Column < Info->Width; Column++) {
      Color = 0;
      if ((Text != NULL) && (Column >= StartX)) {
        Character = (Column - StartX) / (6 * Scale);
        GlyphColumn = ((Column - StartX) / Scale) % 6;
        if ((Character < Length) && (GlyphColumn < 5) &&
            ((JumpLiveGlyph (Text[Character], (Row - TextY) / Scale) & (1U << (4 - GlyphColumn))) != 0))
        {
          Color = Stage >= 90 ? 0x00FF0000U : 0x00FFFFFFU;
        }
      }

      Pixels[Column] = Color;
    }
  }

  MemoryFence ();
}

#endif
