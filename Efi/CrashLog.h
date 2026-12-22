/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  CrashLog - keeps Linux's last crash log across the restart after it.

  A small region at the top of XBL's kernel staging region ("Kernel") is
  handed to Linux as a ramoops node in its devicetree. XBL reserves the
  staging region from its start and only an Android boot loads anything
  there, so what Linux writes is still there after a warm reset.
  Core/CrashLog.h describes the region.
*/

#ifndef __EFI_CRASH_LOG_H__
#define __EFI_CRASH_LOG_H__

#include "Base/OablBase.h"

#include "Efi/Efi.h"

#include "Base/Buffer.h"
#include "Core/Carveouts.h"
#include "Efi/Serial.h"

// Finds the region and keeps a copy of the last crash in it. Call it once,
// before anything boots. Without a staging region reserved as expected there
// is no crash log, and the calls below do nothing.
VOID
CrashLogStart (IN LOG_SINK Log);

// Gets the region, which must stay reserved when an OS boots.
BOOLEAN
CrashLogRegion (OUT CARVEOUTS_REGION *Region);

// How many bytes CrashLogHandOver may add to a devicetree.
UINT32
CrashLogTreeRoom (VOID);

// Adds Linux's part of the region to Fdt as a ramoops node, growing the tree
// within its totalsize. Cap is the size of Fdt's buffer.
VOID
CrashLogHandOver (
  IN OUT UINT8 *Fdt,
  IN UINTN      Cap,
  IN LOG_SINK   Log
);

// Whether a crash is kept.
BOOLEAN
CrashLogKept (VOID);

// Gets the text of the crash kept. Caller frees Out with BufferFree. Fails
// if there is none or it can't be decompressed.
BOOLEAN
CrashLogRead (OUT OABL_BUFFER *Out);

#endif
