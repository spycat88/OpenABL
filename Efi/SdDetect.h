/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  SdDetect - reads the SD slot's card-detect pin, which the selected model's
  devicetree names, through XBL's TLMM or SPMI protocol. A read sends the
  card nothing and never changes the pin, so the menu can read it every
  frame.
*/

#ifndef __EFI_SD_DETECT_H__
#define __EFI_SD_DETECT_H__

#include "Base/OablBase.h"

#include "Core/DeviceTree.h"
#include "Efi/Efi.h"
#include "Efi/Serial.h"

// Checks Pin can be read. A TLMM GPIO is read as it is. A PMIC GPIO is
// read only if XBL left it a digital input: XBL can leave it an output,
// which reads the same whether a card is in or not, and SdccDxe needs it
// left that way. Logs why a PMIC GPIO isn't read.
BOOLEAN
SdDetectSetUp (
  IN CONST SD_DETECT *Pin,
  IN LOG_SINK         Log
);

// Sets *Present from Pin's level and polarity. Fails for SD_DETECT_NONE or
// when XBL's protocol is missing or the read fails.
BOOLEAN
SdDetectRead (
  IN CONST SD_DETECT *Pin,
  OUT BOOLEAN        *Present
);

#endif
