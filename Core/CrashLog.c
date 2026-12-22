/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  CrashLog - the pstore region Linux writes its crash logs to.
*/

#include "Core/CrashLog.h"

#include "Base/Memory.h"
#include "Base/Text.h"

_Static_assert (
  CRASH_LOG_REGION_SIZE % CRASH_LOG_ALIGN == 0,
  "the region is freed around in units of CRASH_LOG_ALIGN"
);

// struct persistent_ram_buffer: PERSISTENT_RAM_SIG ("DBGC"), start and size
// as 32-bit words, then the data.
#define ZONE_SIGNATURE 0x43474244u
#define ZONE_START     4
#define ZONE_SIZE      8
#define ZONE_DATA      12
#define ZONE_DATA_MAX  (CRASH_LOG_ZONE_SIZE - ZONE_DATA)

// Longest record header, from ramoops_write_kmsg_hdr.
#define HEADER_MAX 36

BOOLEAN
CrashLogPlace (
  IN CONST CARVEOUTS_REGION *Within,
  IN CONST CARVEOUTS_TABLE  *Table OPTIONAL,
  IN CONST CARVEOUTS_REGION *Display OPTIONAL,
  OUT UINT64                *Base
)
{
  CONST UINT64 Mask  = ~(UINT64)(CRASH_LOG_ALIGN - 1);
  UINTN        Count = Table ? Table->Count : 0;
  UINT64       At;
  BOOLEAN      Moved = TRUE;

  if (Within->Len < CRASH_LOG_REGION_SIZE) {
    return FALSE;
  }
  At = (Within->Base + Within->Len - CRASH_LOG_REGION_SIZE) & Mask;
  // Move below each region it overlaps, until it overlaps none.
  while (Moved && At >= Within->Base) {
    Moved = FALSE;
    for (UINTN Index = 0; Index <= Count; Index++) {
      CONST CARVEOUTS_REGION *Avoid =
        Index < Count ? &Table->Regions[Index] : Display;

      if (!Avoid || Avoid->Len == 0 || At >= Avoid->Base + Avoid->Len ||
          At + CRASH_LOG_REGION_SIZE <= Avoid->Base) {
        continue;
      }
      if (Avoid->Base < CRASH_LOG_REGION_SIZE) {
        return FALSE;
      }
      At    = (Avoid->Base - CRASH_LOG_REGION_SIZE) & Mask;
      Moved = TRUE;
    }
  }
  if (At < Within->Base) {
    return FALSE;
  }
  *Base = At;
  return TRUE;
}

BOOLEAN
CrashLogParse (
  IN CONST UINT8       *Zone,
  OUT CRASH_LOG_RECORD *Out
)
{
  UINT32    Start = ReadLe32 (Zone + ZONE_START);
  UINT32    Size  = ReadLe32 (Zone + ZONE_SIZE);
  OABL_TEXT Head;
  OABL_TEXT Seconds;
  OABL_TEXT Micros;
  OABL_TEXT Kind;
  UINTN     End;

  // Linux writes each crash from the start of an emptied zone, so the start
  // of the ring is where the data ends, or 0 once the zone is full.
  if (ReadLe32 (Zone) != ZONE_SIGNATURE || Size == 0 || Size > ZONE_DATA_MAX ||
      (Start != Size && Start != 0)) {
    return FALSE;
  }
  Head = (OABL_TEXT){(CONST CHAR8 *)Zone + ZONE_DATA,
                     Size < HEADER_MAX ? Size : HEADER_MAX};
  if (!TextStartsWith (Head, "====") || !TextFindChar (Head, '\n', &End)) {
    return FALSE;
  }
  *Out = (CRASH_LOG_RECORD){0};
  if (!TextSplitOnce (TextSub (Head, 4, End), '.', &Seconds, &Micros)) {
    return FALSE;
  }
  // Kernels that can't compress leave the kind out.
  if (TextSplitOnce (Micros, '-', &Micros, &Kind)) {
    Out->Compressed = TextEqStr (Kind, "C");
    if (!Out->Compressed && !TextEqStr (Kind, "D")) {
      return FALSE;
    }
  }
  Out->Text = (OABL_BYTES){Zone + ZONE_DATA + End + 1, Size - (End + 1)};
  return Out->Text.Len != 0 && TextParseU64 (Seconds, 10, &Out->Seconds) &&
         TextParseU64 (Micros, 10, &Out->Micros);
}

CONST UINT8 *
CrashLogLatest (IN CONST UINT8 *Zones)
{
  CONST UINT8     *Latest = NULL;
  CRASH_LOG_RECORD Best   = {0};

  for (UINTN Index = 0; Index < CRASH_LOG_LINUX_ZONES; Index++) {
    CONST UINT8     *Zone = Zones + Index * CRASH_LOG_ZONE_SIZE;
    CRASH_LOG_RECORD Record;

    if (!CrashLogParse (Zone, &Record)) {
      continue;
    }
    // Linux fills the zones in order, so the later one wins a tie.
    if (!Latest || Record.Seconds > Best.Seconds ||
        (Record.Seconds == Best.Seconds && Record.Micros >= Best.Micros)) {
      Latest = Zone;
      Best   = Record;
    }
  }
  return Latest;
}

UINTN
CrashLogSigned (IN CONST UINT8 *Zones)
{
  UINTN Signed = 0;

  for (UINTN Index = 0; Index < CRASH_LOG_LINUX_ZONES; Index++) {
    if (ReadLe32 (Zones + Index * CRASH_LOG_ZONE_SIZE) == ZONE_SIGNATURE) {
      Signed++;
    }
  }
  return Signed;
}

VOID
CrashLogCopy (
  OUT UINT8      *To,
  IN CONST UINT8 *From
)
{
  UINT32 Size = ReadLe32 (From + ZONE_SIZE);

  WriteLe32 (To, 0);
  CopyMem (To + ZONE_DATA, From + ZONE_DATA, Size);
  WriteLe32 (To + ZONE_START, 0);
  WriteLe32 (To + ZONE_SIZE, Size);
  WriteLe32 (To, ZONE_SIGNATURE);
}

VOID
CrashLogStripLevels (IN OUT OABL_BUFFER *Text)
{
  UINTN   Out       = 0;
  BOOLEAN LineStart = TRUE;

  for (UINTN At = 0; At < Text->Len; At++) {
    if (LineStart && Text->Data[At] == '<') {
      UINTN End = At + 1;

      while (End < Text->Len && Text->Data[End] >= '0' &&
             Text->Data[End] <= '9') {
        End++;
      }
      if (End > At + 1 && End < Text->Len && Text->Data[End] == '>') {
        // The loop steps past the '>'.
        At        = End;
        LineStart = FALSE;
        continue;
      }
    }
    LineStart         = Text->Data[At] == '\n';
    Text->Data[Out++] = Text->Data[At];
  }
  Text->Len = Out;
}
