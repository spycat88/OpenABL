/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  CrashLog - keeps Linux's last crash log across the restart after it.
*/

#include "Efi/CrashLog.h"

#include "Base/Memory.h"
#include "Core/CrashLog.h"
#include "Core/DeviceTree.h"
#include "Core/Soc.h"
#include "Efi/Abl.h"
#include "Efi/Dxe.h"
#include "Efi/Handover.h"
#include "Efi/Quirks.h"

#define PAGE 4096ull

// Most text a crash inflates to. Linux compresses at most 100/45 of a zone
// into one.
#define TEXT_MAX ((UINTN)512 << 10)

// A gzip member's header and trailer, around the deflate stream.
#define GZIP_HEADER  10
#define GZIP_TRAILER 8

// The region's base, or 0 without one.
STATIC UINT64 mBase;

STATIC UINT8 *
Kept (VOID)
{
  return (UINT8 *)(UINTN)(mBase + CRASH_LOG_LINUX_SIZE);
}

// Whether the memory map has all of [Base, Base + Len) as reserved memory.
// The map can split it over several descriptors.
STATIC BOOLEAN
IsReserved (
  IN UINT64 Base,
  IN UINT64 Len
)
{
  UINT64 Found = 0;
  UINTN  Count;
  UINTN  DescriptorSize;
  UINT8 *Map = MemoryMapGet (&Count, &DescriptorSize);

  for (UINTN Index = 0; Map && Index < Count; Index++) {
    CONST EFI_MEMORY_DESCRIPTOR *Descriptor =
      MEMORY_MAP_AT (Map, DescriptorSize, Index);
    UINT64 Start = Descriptor->PhysicalStart;
    UINT64 End   = Start + Descriptor->NumberOfPages * PAGE;

    if (Descriptor->Type != EfiReservedMemoryType) {
      continue;
    }
    Start = Start > Base ? Start : Base;
    End   = End < Base + Len ? End : Base + Len;
    if (Start < End) {
      Found += End - Start;
    }
  }
  FreePool (Map);
  return Found == Len;
}

// Writes the caches back to memory: a reset loses what is only in them.
STATIC VOID
WriteBack (
  IN CONST UINT8 *Data,
  IN UINTN        Len
)
{
#if defined(__aarch64__)
  UINTN End = (UINTN)Data + Len;

  for (UINTN Address = (UINTN)Data & ~(UINTN)63; Address < End; Address += 64) {
    __asm__ volatile ("dc civac, %0" : : "r"(Address) : "memory");
  }
  __asm__ volatile ("dsb sy" : : : "memory");
#else
  (VOID)Data;
  (VOID)Len;
#endif
}

// Diagnostic: finds out which memory keeps its contents across a reset. Each
// start checks the page of marks the last one left at each place, then writes
// it again. The places in free memory stay reserved, so Linux doesn't use them.

#define PROBE_WORDS (PAGE / sizeof (UINT64))
#define PROBE_MARK  0x4f41424c50524f42ull
// Marks are this far apart below and above 4 GiB.
#define PROBE_STEP_LOW  (128ull << 20)
#define PROBE_STEP_HIGH (1024ull << 20)
// What is reserved for a page of marks: UEFI's unit for reserved memory.
#define PROBE_PAGES (CRASH_LOG_ALIGN / PAGE)

// Checks the marks at Base, logs what is left of them and writes them again.
STATIC VOID
ProbeAt (
  IN UINT64       Base,
  IN CONST CHAR8 *Where,
  IN LOG_SINK     Log
)
{
  volatile UINT64 *Words = (volatile UINT64 *)(UINTN)Base;
  UINT64           First = Words[0];
  UINT32           Same  = 0;
  UINT32           Zero  = 0;

  for (UINTN Index = 0; Index < PROBE_WORDS; Index++) {
    UINT64 Word = Words[Index];

    if (Word == (PROBE_MARK ^ (Base + Index))) {
      Same++;
    } else if (Word == 0) {
      Zero++;
    }
  }
  LogPrint (
    Log, "crash-probe: %s @0x%llx: %u kept, %u zero of %u, first %016llx",
    Where, (UINT64)Base, Same, Zero, (UINT32)PROBE_WORDS, (UINT64)First
  );
  for (UINTN Index = 0; Index < PROBE_WORDS; Index++) {
    Words[Index] = PROBE_MARK ^ (Base + Index);
  }
  WriteBack ((CONST UINT8 *)(UINTN)Base, PAGE);
}

// Whether [Base, Base + CRASH_LOG_ALIGN) is clear of Table's carveouts, which
// the CPU may not be allowed to touch.
STATIC BOOLEAN
ProbeClear (
  IN CONST CARVEOUTS_TABLE *Table,
  IN UINT64                 Base
)
{
  for (UINTN Index = 0; Index < Table->Count; Index++) {
    CONST CARVEOUTS_REGION *Region = &Table->Regions[Index];

    if (Base < Region->Base + Region->Len &&
        Region->Base < Base + CRASH_LOG_ALIGN) {
      return FALSE;
    }
  }
  return TRUE;
}

// Probes free memory, only on a chip whose carveouts are known.
STATIC VOID
ProbeFree (IN LOG_SINK Log)
{
  CONST CARVEOUTS_TABLE *Table = SocCarveouts (QuirksChipId ());
  UINTN                  Count;
  UINTN                  DescriptorSize;
  UINT8                 *Map;

  if (!Table || !(Map = MemoryMapGet (&Count, &DescriptorSize))) {
    LogLine (Log, "crash-probe: free memory not probed");
    return;
  }
  for (UINTN Index = 0; Index < Count; Index++) {
    CONST EFI_MEMORY_DESCRIPTOR *Descriptor =
      MEMORY_MAP_AT (Map, DescriptorSize, Index);
    UINT64 Start = Descriptor->PhysicalStart;
    UINT64 End   = Start + Descriptor->NumberOfPages * PAGE;
    UINT64 Step  = Start < (4ull << 30) ? PROBE_STEP_LOW : PROBE_STEP_HIGH;

    if (Descriptor->Type != EfiConventionalMemory) {
      continue;
    }
    for (UINT64 Base = (Start + Step - 1) / Step * Step;
         Base + CRASH_LOG_ALIGN <= End; Base += Step) {
      EFI_PHYSICAL_ADDRESS At = Base;

      if (ProbeClear (Table, Base) &&
          gBS->AllocatePages (
            AllocateAddress, EfiReservedMemoryType, (UINTN)PROBE_PAGES, &At
          ) == EFI_SUCCESS) {
        ProbeAt (Base, "free memory", Log);
      }
    }
  }
  FreePool (Map);
}

VOID
CrashLogStart (IN LOG_SINK Log)
{
  CARVEOUTS_REGION Kernel;
  CARVEOUTS_REGION Display = {0};
  BOOLEAN HaveDisplay = HandoverDisplayRegion (&Display.Base, &Display.Len);
  CONST UINT8     *Latest;
  CRASH_LOG_RECORD Record;
  UINT64           Base;
  UINT32           Kind;

  mBase = 0;
  if (!HandoverKernelRegion (&Kernel.Base, &Kernel.Len)) {
    LogLine (Log, "crash-log: no kernel staging region: no crash log");
    return;
  }
  if (!CrashLogPlace (
        &Kernel, SocCarveouts (QuirksChipId ()), HaveDisplay ? &Display : NULL,
        &Base
      )) {
    LogLine (Log, "crash-log: no room in the kernel staging region");
    return;
  }
  // Reserved is how Linux must find it, and system memory is what the
  // hand-over can free around.
  if (!DxeKindAt (Base, &Kind) || Kind != DXE_GCD_SYSTEM_MEMORY ||
      !IsReserved (Base, CRASH_LOG_REGION_SIZE)) {
    LogPrint (
      Log, "crash-log: 0x%llx isn't reserved system memory: no crash log",
      (UINT64)Base
    );
    return;
  }
  mBase  = Base;
  Latest = CrashLogLatest ((CONST UINT8 *)(UINTN)mBase);
  if (Latest) {
    CrashLogCopy (Kept (), Latest);
    WriteBack (Kept (), CRASH_LOG_ZONE_SIZE);
  }
  if (CrashLogParse (Kept (), &Record)) {
    LogPrint (
      Log,
      "crash-log: region @0x%llx, %s Linux crash of %llu.%06llu, %llu bytes%s",
      (UINT64)mBase, Latest ? "a" : "an earlier", Record.Seconds, Record.Micros,
      (UINT64)Record.Text.Len, Record.Compressed ? " compressed" : ""
    );
  } else {
    CONST UINT8 *Zones = (CONST UINT8 *)(UINTN)mBase;

    // Tells a crash that Linux didn't save from memory that was lost.
    LogPrint (
      Log,
      "crash-log: region @0x%llx, no crash, %llu of %u zones set up by Linux, "
      "starts %08x %08x %08x",
      (UINT64)mBase, (UINT64)CrashLogSigned (Zones), CRASH_LOG_LINUX_ZONES,
      ReadLe32 (Zones), ReadLe32 (Zones + 4), ReadLe32 (Zones + 8)
    );
    // Linux doesn't know of OpenABL's zone, and it holds nothing now.
    ProbeAt (mBase + CRASH_LOG_LINUX_SIZE + PAGE, "crash region", Log);
    ProbeAt (mBase + CRASH_LOG_REGION_SIZE - PAGE, "crash region", Log);
  }
  ProbeFree (Log);
}

BOOLEAN
CrashLogRegion (OUT CARVEOUTS_REGION *Region)
{
  *Region = (CARVEOUTS_REGION){mBase, CRASH_LOG_REGION_SIZE};
  return mBase != 0;
}

UINT32
CrashLogTreeRoom (VOID)
{
  return mBase ? DT_RAMOOPS_ROOM : 0;
}

VOID
CrashLogHandOver (
  IN OUT UINT8 *Fdt,
  IN UINTN      Cap,
  IN LOG_SINK   Log
)
{
  STATIC CONST CHAR8 *CONST Results[] = {
    [DT_RAMOOPS_ADDED]    = "added",
    [DT_RAMOOPS_REPLACED] = "added in place of the tree's own",
    [DT_RAMOOPS_PRESENT]  = "there already",
    [DT_RAMOOPS_TAKEN]    = "not added: the tree uses that memory",
  };
  DT_RAMOOPS Result;
  DT_ERROR   Error;

  if (!mBase) {
    return;
  }
  Error = DtAddRamoops (
    Fdt, Cap, mBase, CRASH_LOG_LINUX_SIZE, CRASH_LOG_ZONE_SIZE, &Result
  );
  LogPrint (
    Log, "crash-log: ramoops node @0x%llx: %s", (UINT64)mBase,
    Error == DT_OK         ? Results[Result]
    : Error == DT_NO_SPACE ? "no room in the tree"
                           : "the tree can't be edited"
  );
}

BOOLEAN
CrashLogKept (VOID)
{
  CRASH_LOG_RECORD Record;

  return mBase && CrashLogParse (Kept (), &Record);
}

// Inflates a raw deflate stream with the ABL's gzip decompress, which wants
// a gzip header but doesn't check the trailer.
STATIC BOOLEAN
Inflate (
  IN OABL_BYTES    Stream,
  OUT OABL_BUFFER *Out
)
{
  STATIC CONST UINT8 Header[GZIP_HEADER] = {0x1f, 0x8b, 8};
  OABL_BUFFER        Gzip                = {0};
  UINTN              Written             = 0;
  UINTN              Used                = 0;
  BOOLEAN            Ok;

  Ok =
    BufferAppend (&Gzip, Header, sizeof (Header)) &&
    BufferAppend (&Gzip, Stream.Ptr, Stream.Len) &&
    BufferAppendZeros (&Gzip, GZIP_TRAILER) && BufferReserve (Out, TEXT_MAX) &&
    AblLibInflate (Gzip.Data, Gzip.Len, Out->Data, TEXT_MAX, &Written, &Used) ==
      EFI_SUCCESS;
  BufferFree (&Gzip);
  if (!Ok) {
    BufferFree (Out);
    return FALSE;
  }
  Out->Len = Written;
  return TRUE;
}

BOOLEAN
CrashLogRead (OUT OABL_BUFFER *Out)
{
  CRASH_LOG_RECORD Record;

  *Out = (OABL_BUFFER){0};
  if (!mBase || !CrashLogParse (Kept (), &Record)) {
    return FALSE;
  }
  if (Record.Compressed ? !Inflate (Record.Text, Out)
                        : !BufferFrom (Out, Record.Text.Ptr, Record.Text.Len)) {
    return FALSE;
  }
  CrashLogStripLevels (Out);
  return TRUE;
}
