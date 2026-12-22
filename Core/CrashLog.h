/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  CrashLog - the pstore region Linux writes its crash logs to, and the
  format of the logs in it.

  The region starts with the area Linux's ramoops driver gets, split into
  zones of CRASH_LOG_ZONE_SIZE, one for each crash (oops or panic). One more
  zone after them is OpenABL's own copy of the last crash, which Linux isn't
  told about: systemd-pstore deletes Linux's own once it has saved them.

  A zone is fs/pstore/ram_core.c's struct persistent_ram_buffer: a
  signature, the start and the size of its data, then the data. For a crash
  that is fs/pstore/ram.c's "====<seconds>.<microseconds>-<C or D>\n", then
  the text, as a raw deflate stream for C.
*/

#ifndef __CORE_CRASH_LOG_H__
#define __CORE_CRASH_LOG_H__

#include "Base/OablBase.h"

#include "Base/Buffer.h"
#include "Core/Carveouts.h"

#define CRASH_LOG_ZONE_SIZE 0x20000u
// Zones Linux gets, and the size of the area they make up.
#define CRASH_LOG_LINUX_ZONES 4u
#define CRASH_LOG_LINUX_SIZE  (CRASH_LOG_LINUX_ZONES * CRASH_LOG_ZONE_SIZE)
// OpenABL's copy follows them.
#define CRASH_LOG_REGION_SIZE (CRASH_LOG_LINUX_SIZE + CRASH_LOG_ZONE_SIZE)
// The region's alignment, and what its size is a multiple of: UEFI frees
// reserved memory on AArch64 in units of 64 KiB.
#define CRASH_LOG_ALIGN 0x10000u

// A crash in a zone. Text points into the zone.
typedef struct _CRASH_LOG_RECORD {
  // When it happened, by Linux's clock.
  UINT64 Seconds, Micros;
  // Text is a raw deflate stream.
  BOOLEAN    Compressed;
  OABL_BYTES Text;
} CRASH_LOG_RECORD;

// Picks the highest place in Within for the region that overlaps neither
// Table's carveouts nor Display. Both the boot that hands the region to
// Linux and the one after a crash must pick the same, so it depends on
// nothing else.
BOOLEAN
CrashLogPlace (
  IN CONST CARVEOUTS_REGION *Within,
  IN CONST CARVEOUTS_TABLE  *Table OPTIONAL,
  IN CONST CARVEOUTS_REGION *Display OPTIONAL,
  OUT UINT64                *Base
);

// Reads the crash in Zone, CRASH_LOG_ZONE_SIZE bytes. Fails if it holds
// none, such as memory that lost its contents.
BOOLEAN
CrashLogParse (
  IN CONST UINT8       *Zone,
  OUT CRASH_LOG_RECORD *Out
);

// Finds the zone with the latest crash of the CRASH_LOG_LINUX_ZONES at
// Zones. Returns NULL if none holds one.
CONST UINT8 *
CrashLogLatest (IN CONST UINT8 *Zones);

// Counts the CRASH_LOG_LINUX_ZONES at Zones that have Linux's signature.
// Linux puts it in all of them when its driver starts, so with none either it
// didn't start or the memory lost its contents.
UINTN
CrashLogSigned (IN CONST UINT8 *Zones);

// Copies zone From, which holds a crash, to zone To. The signature goes in
// last, so a copy that was cut short doesn't count as a crash.
VOID
CrashLogCopy (
  OUT UINT8      *To,
  IN CONST UINT8 *From
);

// Removes the "<level>" in front of each line of a kernel log.
VOID
CrashLogStripLevels (IN OUT OABL_BUFFER *Text);

#endif
