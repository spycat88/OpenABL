/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  SdDetect - reads the SD slot's card-detect pin.
*/

#include "Efi/SdDetect.h"

#include "Base/OablBase.h"

#include "Efi/Serial.h"

// XBL's TLMM and SPMI protocols, as in DisplayHandover.c. The ABL's tree
// has no headers for them.

STATIC EFI_GUID mTlmmGuid = {0xad9aec18,
                             0x7bf0,
                             0x4809,
                             {0x9e, 0x96, 0x30, 0x12, 0x30, 0x9f, 0x3d, 0xf7}};
// gQcomSPMIProtocolGuid (EFISPMI.h), the same on XF and MXF.
STATIC EFI_GUID mSpmiGuid = {0xfa5f306b,
                             0xf47d,
                             0x4ac4,
                             {0xa4, 0x7d, 0x88, 0x2f, 0x82, 0x04, 0xec, 0x30}};

// EFI_TLMM_PROTOCOL, up to GpioIn (its functions take no This).
typedef struct _TLMM_PROTOCOL {
  UINT64 Revision;
  UINTN  ConfigGpio;
  UINTN  ConfigGpioGroup;
  EFI_STATUS (EFIAPI *GpioIn) (
    IN UINT32   Config,
    OUT UINT32 *Value
  );
} TLMM_PROTOCOL;
_Static_assert (
  __builtin_offsetof (
    TLMM_PROTOCOL,
    GpioIn
  ) == 24,
  "EFI_TLMM_PROTOCOL's layout"
);

// EFI_GPIO_CFG's word for Pin: function 0, input, no pull, 2 mA. GpioIn
// reads the level only; it doesn't apply the rest.
STATIC UINT32
TlmmInput (IN UINT16 Pin)
{
  return ((UINT32)Pin & 0x3ff) << 4 | 0x20000000;
}

// EFI_QCOM_SPMI_PROTOCOL, up to WriteLong. ReadLong returns 0 on success. XF
// builds (revision 0x10001: SM8250, SM6115) take (This, SlaveId, Priority,
// Register, Data, Len), and ReadLong a bytes-read count after. MXF builds
// (0x10003: SM4450, SM8550 and later) add a BusId after This. Only
// ReadLong is called: the menu never changes the pin.
typedef struct _SPMI_PROTOCOL {
  UINT64 Revision;
  UINTN  ReadLong;
  UINTN  WriteLong;
} SPMI_PROTOCOL;
typedef UINT32 (EFIAPI *SPMI_READ_LONG_XF) (
  IN SPMI_PROTOCOL *This,
  IN UINT32         SlaveId,
  IN UINT32         Priority,
  IN UINT32         Address,
  OUT UINT8        *Data,
  IN UINT32         Len,
  OUT UINT32       *Read
);
typedef UINT32 (EFIAPI *SPMI_READ_LONG_MXF) (
  IN SPMI_PROTOCOL *This,
  IN UINT32         BusId,
  IN UINT32         SlaveId,
  IN UINT32         Priority,
  IN UINT32         Address,
  OUT UINT8        *Data,
  IN UINT32         Len,
  OUT UINT32       *Read
);
_Static_assert (
  __builtin_offsetof (
    SPMI_PROTOCOL,
    WriteLong
  ) == 16,
  "EFI_QCOM_SPMI_PROTOCOL's layout"
);
#define SPMI_REVISION_BUS_ID 0x10003u
#define SPMI_PRIORITY_LOW    0u
#define SPMI_SUCCESS         0u
// The PMICs with the SD card-detect line are on bus 0.
#define SPMI_BUS 0u
// A PMIC GPIO's registers: the real-time status, whose bit 0 is the input
// level, and the mode.
#define PMIC_GPIO_RT_STS     0x10u
#define PMIC_GPIO_MODE_CTL   0x40u
#define PMIC_GPIO_MODE_INPUT 0x00u

STATIC BOOLEAN
TlmmLevel (
  IN UINT16    Pin,
  OUT BOOLEAN *High
)
{
  STATIC TLMM_PROTOCOL *Tlmm;
  UINT32                Value = 0;

  if (!Tlmm) {
    Tlmm = LocateProtocol (&mTlmmGuid);
  }
  if (!Tlmm || Tlmm->GpioIn (TlmmInput (Pin), &Value) != EFI_SUCCESS) {
    return FALSE;
  }
  *High = Value != 0;
  return TRUE;
}

// GPIO Pin's register Offset.
STATIC UINT32
PmicGpioReg (
  IN CONST SD_DETECT *Pin,
  IN UINT32           Offset
)
{
  // GPIO n's peripheral follows the block's first, GPIO 1.
  return (UINT32)Pin->Base + (UINT32)(Pin->Pin - 1) * 0x100 + Offset;
}

STATIC UINT32
SpmiRead (
  IN SPMI_PROTOCOL *Protocol,
  IN UINT8          SlaveId,
  IN UINT32         Address,
  OUT UINT8        *Value
)
{
  UINT32 Read = 0;

  if (Protocol->Revision >= SPMI_REVISION_BUS_ID) {
    return ((SPMI_READ_LONG_MXF)Protocol->ReadLong) (
      Protocol, SPMI_BUS, SlaveId, SPMI_PRIORITY_LOW, Address, Value, 1, &Read
    );
  }
  return ((SPMI_READ_LONG_XF)Protocol->ReadLong) (
    Protocol, SlaveId, SPMI_PRIORITY_LOW, Address, Value, 1, &Read
  );
}

STATIC SPMI_PROTOCOL *
Spmi (VOID)
{
  STATIC SPMI_PROTOCOL *Found;

  if (!Found) {
    Found = LocateProtocol (&mSpmiGuid);
  }
  return Found;
}

// A PMIC pin this can address.
STATIC BOOLEAN
PmicPinOk (IN CONST SD_DETECT *Pin)
{
  return Pin->Pin != 0 && PmicGpioReg (Pin, 0xff) <= 0xffff;
}

STATIC BOOLEAN
PmicReg (
  IN CONST SD_DETECT *Pin,
  IN UINT32           Offset,
  OUT UINT8          *Value
)
{
  SPMI_PROTOCOL *Protocol = Spmi ();

  return PmicPinOk (Pin) && Protocol &&
         SpmiRead (Protocol, Pin->Sid, PmicGpioReg (Pin, Offset), Value) ==
           SPMI_SUCCESS;
}

STATIC BOOLEAN
PmicLevel (
  IN CONST SD_DETECT *Pin,
  OUT BOOLEAN        *High
)
{
  UINT8 Data = 0;

  if (!PmicReg (Pin, PMIC_GPIO_RT_STS, &Data)) {
    return FALSE;
  }
  *High = (Data & 1) != 0;
  return TRUE;
}

BOOLEAN
SdDetectSetUp (
  IN CONST SD_DETECT *Pin,
  IN LOG_SINK         Log
)
{
  UINT8 Mode = 0;

  if (Pin->Kind == SD_DETECT_TLMM) {
    return TRUE;
  }
  if (Pin->Kind != SD_DETECT_PMIC ||
      !PmicReg (Pin, PMIC_GPIO_MODE_CTL, &Mode)) {
    return FALSE;
  }
  // XBL leaves PM8550 GPIO 12 a digital output driven high, which reads
  // the same whether a card is in or not. Changing its mode, even for a
  // moment to read it, leaves SM8550's SdccDxe unable to bring up a card
  // put in later, so such a pin isn't watched.
  if (Mode != PMIC_GPIO_MODE_INPUT) {
    LogPrint (
      Log,
      "SD card-detect: PMIC GPIO %u (sid %u) is in mode %u, not an input; "
      "SdccDxe needs it left so",
      Pin->Pin, Pin->Sid, Mode
    );
    return FALSE;
  }
  return TRUE;
}

BOOLEAN
SdDetectRead (
  IN CONST SD_DETECT *Pin,
  OUT BOOLEAN        *Present
)
{
  BOOLEAN High = FALSE;
  BOOLEAN Ok;

  switch (Pin->Kind) {
  case SD_DETECT_TLMM:
    Ok = TlmmLevel (Pin->Pin, &High);
    break;
  case SD_DETECT_PMIC:
    Ok = PmicLevel (Pin, &High);
    break;
  default:
    return FALSE;
  }
  if (Ok) {
    *Present = Pin->ActiveLow ? !High : High;
  }
  return Ok;
}
