// SPDX-License-Identifier: BSD-2-Clause
#include "BootMenu.h"
#include "UsbDiagnosticsAbi.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/EFIChargerEx.h>

#if DODGE_UCSI_ABI
#define UCSI_SIZE 48
#define CCI_UNSUPPORTED BIT25
#define CCI_RESET BIT27
#define CCI_BUSY BIT28
#define CCI_ACK BIT29
#define CCI_ERROR BIT30
#define CCI_COMPLETE BIT31
#define ACK_COMMAND (0x04ULL | BIT17)

// Standalone functions, without a This argument. Verified against dodge's binary.
typedef EFI_STATUS (EFIAPI *GLINK_READ)(VOID **Buffer, UINT8 Size);
typedef EFI_STATUS (EFIAPI *GLINK_WRITE)(VOID *Buffer, UINT8 Size);
typedef EFI_STATUS (EFIAPI *GLINK_OPEN)(VOID);
typedef EFI_STATUS (EFIAPI *GLINK_STATE)(BOOLEAN *Open);
typedef struct {
  UINT64 Revision;
  GLINK_READ Read;
  GLINK_WRITE Write;
  VOID *ReadAltMode;
  VOID *WriteAltMode;
  VOID *GetBattery;
  VOID *GetPower;
  VOID *CheckPower;
  GLINK_OPEN Open;
  GLINK_STATE State;
} PMIC_GLINK;
STATIC_ASSERT (OFFSET_OF (PMIC_GLINK, Open) == 0x40, "PMIC GLINK ABI");

STATIC EFI_GUID mGlinkGuid = { 0x7429eb07, 0xf2e3, 0x4a6b, { 0xaa, 0x96, 0xc9, 0x09, 0xcd, 0x95, 0x6e, 0xf7 } };
STATIC EFI_GUID mTransportGuid = { 0x3bfcf64d, 0x00cd, 0x41cb, { 0xbe, 0xa5, 0xa7, 0x6c, 0x3a, 0x24, 0x3d, 0xed } };
STATIC EFI_GUID mPilGuid = { 0x1f4f1da3, 0x4d8d, 0x4894, { 0xba, 0x2a, 0x13, 0xd3, 0x20, 0x7f, 0x97, 0x39 } };

typedef struct {
  PMIC_GLINK *Glink;
  UINT16 Version;
  UINT8 Connector;
  UINT8 ConnectorCount;
  BOOLEAN Ccom;
  BOOLEAN CapsValid;
  UINT8 PortModes;
  UINT8 PortFlags;
  UINT32 LiveCci;
  UINT32 CommandCci;
  UINT8 Message[16];
  UINTN MessageSize;
  BOOLEAN PortStatusValid;
  UINT16 PortStatus;
  BOOLEAN ErrorValid;
  UINT16 ErrorBits;
  UINT64 Command;
  EFI_STATUS Result;
  EFI_STATUS AckResult;
  EFI_STATUS OpenResult;
  EFI_STATUS StateResult;
  EFI_STATUS ReadResult;
  EFI_STATUS WaitResult;
  UINTN Polls;
  UINT64 ElapsedMs;
  BOOLEAN Open;
} UCSI_SESSION;

STATIC EFI_STATUS
CheckChannel (UCSI_SESSION *Session)
{
  Session->Open = FALSE;
  Session->StateResult = Session->Glink->State (&Session->Open);
  return Session->StateResult;
}

STATIC EFI_STATUS
ReadTransport (UCSI_SESSION *Session, UINT8 *Buffer)
{
  ZeroMem (Buffer, UCSI_SIZE);
  VOID *Target = Buffer;
  CHAR16 State[80];
  UnicodeSPrint (State, sizeof State, L"State: %r, Open=%u", Session->StateResult, Session->Open);
  CONST CHAR16 *CONST Rows[] = { State, L"Calling Glink->Read()", L"Waiting for the driver transport timeout" };
  ShowProgress (L"UCSI transport", Rows, ARRAY_SIZE (Rows));
  EFI_STATUS Status = Session->Glink->Read (&Target, UCSI_SIZE);
  Session->ReadResult = Status;
  if (!EFI_ERROR (Status)) {
    Session->Version = ReadUnaligned16 (Buffer);
    Session->LiveCci = ReadUnaligned32 (Buffer + 4);
  }
  return Status;
}

STATIC EFI_STATUS
ReadUcsi (UCSI_SESSION *Session, UINT8 *Buffer)
{
  Session->ReadResult = EFI_NOT_STARTED;
  if (Session->Glink == NULL) {
    return EFI_NOT_FOUND;
  }
  EFI_STATUS Status = CheckChannel (Session);
  if (EFI_ERROR (Status) || !Session->Open) {
    return EFI_ERROR (Status) ? Status : EFI_NOT_READY;
  }
  return ReadTransport (Session, Buffer);
}

STATIC VOID
ChannelProgress (UCSI_SESSION *Session, CONST CHAR16 *Stage)
{
  CHAR16 Open[80], State[80], Wait[80];
  UnicodeSPrint (Open, sizeof Open, L"Glink->Open(): %r", Session->OpenResult);
  UnicodeSPrint (State, sizeof State, L"Glink->State(): %r, Open=%u", Session->StateResult, Session->Open);
  UnicodeSPrint (Wait, sizeof Wait, L"Elapsed %lu ms, polls %u (limit 10 s)", Session->ElapsedMs, Session->Polls);
  CONST CHAR16 *CONST Rows[] = { Stage, Open, State, Wait };
  ShowProgress (L"GLINK channel", Rows, ARRAY_SIZE (Rows));
}

STATIC EFI_STATUS
OpenChannel (UCSI_SESSION *Session)
{
  UINT64 Start = GetPerformanceCounter ();
  Session->OpenResult = EFI_NOT_STARTED;
  Session->StateResult = EFI_NOT_STARTED;
  Session->ReadResult = EFI_NOT_STARTED;
  Session->WaitResult = EFI_NOT_STARTED;
  Session->Open = FALSE;
  Session->Polls = 0;
  Session->ElapsedMs = 0;
  ChannelProgress (Session, L"Calling Glink->Open() (driver timeout applies)");
  Session->OpenResult = Session->Glink->Open ();
  for (;;) {
    CheckChannel (Session);
    ++Session->Polls;
    Session->ElapsedMs = GetTimeInNanoSecond (GetPerformanceCounter () - Start) / 1000000;
    ChannelProgress (Session, L"Waiting for remote channel OPEN callback");
    if (Session->ElapsedMs >= 10000) {
      Session->WaitResult = EFI_TIMEOUT;
      break;
    }
    if (EFI_ERROR (Session->StateResult)) {
      Session->WaitResult = Session->StateResult;
      break;
    }
    if (Session->Open) {
      Session->WaitResult = EFI_SUCCESS;
      break;
    }
    gBS->Stall (100000);
  }
  return Session->WaitResult;
}

STATIC EFI_STATUS
WaitUcsi (UCSI_SESSION *Session, UINT32 Completion, UINT8 *Buffer)
{
  // Each transport call has its own driver timeout. Stop on the first failure.
  for (UINTN Attempt = 0; Attempt < 50; ++Attempt) {
    EFI_STATUS Status = ReadUcsi (Session, Buffer);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    UINT32 Cci = Session->LiveCci;
    if ((Cci & CCI_BUSY) == 0 && (Cci & Completion) != 0) {
      return EFI_SUCCESS;
    }
    gBS->Stall (100000);
  }
  return EFI_TIMEOUT;
}

STATIC EFI_STATUS
WriteControl (UCSI_SESSION *Session, UINT64 Command)
{
  UINT8 Buffer[UCSI_SIZE] = { 0 };
  WriteUnaligned64 (Buffer + 8, Command);
  return Session->Glink->Write (Buffer, sizeof Buffer);
}

STATIC EFI_STATUS
AckUcsi (UCSI_SESSION *Session)
{
  UINT8 Buffer[UCSI_SIZE];
  EFI_STATUS Status = WriteControl (Session, ACK_COMMAND);
  if (!EFI_ERROR (Status)) {
    Status = WaitUcsi (Session, CCI_ACK, Buffer);
    if (!EFI_ERROR (Status) && (Session->LiveCci & (CCI_ERROR | CCI_UNSUPPORTED)) != 0) {
      Status = EFI_DEVICE_ERROR;
    }
  }
  Session->AckResult = Status;
  return Status;
}

STATIC EFI_STATUS
CommandUcsi (UCSI_SESSION *Session, UINT64 Command)
{
  UINT8 Buffer[UCSI_SIZE];
  Session->Command = Command;
  Session->CommandCci = 0;
  Session->MessageSize = 0;
  ZeroMem (Session->Message, sizeof Session->Message);
  Session->AckResult = EFI_NOT_STARTED;
  EFI_STATUS Status = ReadUcsi (Session, Buffer);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  // The reviewed transport carries the UCSI 1.x register block.
  if (Session->Version < 0x0100 || Session->Version >= 0x0200) {
    return EFI_UNSUPPORTED;
  }
  if ((Command != 1) && (Session->LiveCci & CCI_BUSY) != 0) {
    return EFI_NOT_READY;
  }
  if (Command != 1 && (Session->LiveCci & CCI_COMPLETE) != 0) {
    Status = AckUcsi (Session);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }
  Status = WriteControl (Session, Command);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = WaitUcsi (Session, Command == 1 ? CCI_RESET : CCI_COMPLETE, Buffer);
  Session->CommandCci = Session->LiveCci;
  if (EFI_ERROR (Status)) {
    return Status;
  }
  UINTN Length = (Session->CommandCci >> 8) & 0xFF;
  Session->MessageSize = MIN (Length, sizeof Session->Message);
  CopyMem (Session->Message, Buffer + 16, Session->MessageSize);
  if ((Session->CommandCci & (CCI_ERROR | CCI_UNSUPPORTED)) == 0) {
    if ((Command & 0xFF) == 0x12 && Length >= 4) {
      Session->PortStatus = ReadUnaligned16 (Buffer + 18);
      Session->PortStatusValid = TRUE;
    } else if (Command == 0x13 && Length >= 2) {
      Session->ErrorBits = ReadUnaligned16 (Buffer + 16);
      Session->ErrorValid = TRUE;
    }
  }
  if (Command != 1) {
    Status = AckUcsi (Session);
  }
  if ((Session->CommandCci & CCI_UNSUPPORTED) != 0) {
    return EFI_UNSUPPORTED;
  }
  if ((Session->CommandCci & CCI_ERROR) != 0) {
    return EFI_DEVICE_ERROR;
  }
  if (Length > sizeof Session->Message) {
    return EFI_BAD_BUFFER_SIZE;
  }
  return Status;
}

STATIC EFI_STATUS
QueryCapabilities (UCSI_SESSION *Session)
{
  Session->CapsValid = FALSE;
  EFI_STATUS Status = CommandUcsi (Session, 0x06);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (Session->MessageSize < 16 || (Session->Message[4] & 0x7F) == 0) {
    return EFI_COMPROMISED_DATA;
  }
  Session->ConnectorCount = Session->Message[4] & 0x7F;
  Session->Ccom = (Session->Message[5] & BIT0) != 0;
  if (Session->Connector > Session->ConnectorCount) {
    Session->Connector = 1;
  }
  Status = CommandUcsi (Session, 0x07ULL | ((UINT64)Session->Connector << 16));
  if (!EFI_ERROR (Status)) {
    if (Session->MessageSize < 2) {
      return EFI_COMPROMISED_DATA;
    }
    Session->PortModes = Session->Message[0];
    Session->PortFlags = Session->Message[1];
    Session->CapsValid = TRUE;
  }
  return Status;
}

STATIC EFI_STATUS
SetCcMode (UCSI_SESSION *Session, UINTN Mode)
{
  EFI_STATUS Status = QueryCapabilities (Session);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (!Session->Ccom || (Session->PortModes & BIT2) == 0) {
    return EFI_UNSUPPORTED;
  }
  if ((Mode == 1 && (Session->PortFlags & BIT0) == 0) ||
      (Mode == 2 && (Session->PortFlags & BIT1) == 0)) {
    return EFI_UNSUPPORTED;
  }
  return CommandUcsi (Session, 0x08ULL | ((UINT64)Session->Connector << 16) | ((UINT64)Mode << 23));
}

STATIC VOID
MessageHex (CHAR16 *Line, UINTN Size, CONST UINT8 *Bytes)
{
  UnicodeSPrint (Line, Size, L"%02x %02x %02x %02x %02x %02x %02x %02x",
                Bytes[0], Bytes[1], Bytes[2], Bytes[3], Bytes[4], Bytes[5], Bytes[6], Bytes[7]);
}
#endif

VOID
ShowUcsiDiagnostics (VOID)
{
#if DODGE_UCSI_ABI
  enum { Back, Open, State, Read, DirectRead, Initialize, Capabilities, Connector, PortStatus, Errors, Drp, Source, Sink };
  UCSI_SESSION Session = {
    .Connector = 1, .Result = EFI_NOT_STARTED, .AckResult = EFI_NOT_STARTED,
    .OpenResult = EFI_NOT_STARTED, .StateResult = EFI_NOT_STARTED,
    .ReadResult = EFI_NOT_STARTED, .WaitResult = EFI_NOT_STARTED
  };
  EFI_STATUS Status = gBS->LocateProtocol (&mGlinkGuid, NULL, (VOID **)&Session.Glink);
  if (!EFI_ERROR (Status) && (Session.Glink == NULL || Session.Glink->Revision != 0x1000B)) {
    Status = EFI_INCOMPATIBLE_VERSION;
  }
  if (EFI_ERROR (Status)) {
    SetMenuStatus (L"PMIC GLINK: %r", Status);
    return;
  }
  CHAR16 Port[80], Transport[80], Version[80], Live[80], Result[80], Last[80], Ack[80];
  CHAR16 Caps[80], Modes[80], Message[2][80], Flags[80], Length[80], Attachment[80], Error[80];
  CHAR16 OpenStatus[80], StateStatus[80], ReadStatus[80], WaitStatus[80], Glink[80], Pil[80], Charger[80];
  CONST CHAR16 *CONST Rows[] = {
    L"Back", L"Open GLINK channel (driver timeout applies)", L"Check Glink->State()",
    L"Read UCSI buffer", L"Probe Glink->Read() directly", L"Initialize / reset PPM",
    L"Query capabilities", Port, L"Get connector status", L"Get error status",
    L"Set CC mode DRP", L"Set CC mode Source (Rp)", L"Set CC mode Sink (Rd)",
    OpenStatus, StateStatus, Transport, ReadStatus, WaitStatus, Glink, Pil, Charger,
    L"charger_pd runtime state: unverified",
    Version, Caps, Modes, Attachment, Error, Result, Last, Flags, Live, Ack, Length,
    Message[0], Message[1]
  };
  STATIC CONST CHAR16 *CONST Confirm[] = { L"Cancel", L"Apply" };
  UINTN Selected = 0;
  for (;;) {
    UnicodeSPrint (Port, sizeof Port, L"Connector: %u (select to change)", Session.Connector);
    UnicodeSPrint (OpenStatus, sizeof OpenStatus, L"Glink->Open(): %r", Session.OpenResult);
    UnicodeSPrint (StateStatus, sizeof StateStatus, L"Glink->State(): %r", Session.StateResult);
    UnicodeSPrint (Transport, sizeof Transport, L"Open output: %u (valid if State succeeds)", Session.Open);
    UnicodeSPrint (ReadStatus, sizeof ReadStatus, L"Glink->Read(): %r", Session.ReadResult);
    UnicodeSPrint (WaitStatus, sizeof WaitStatus, L"Wait: %r, %lu ms, %u polls", Session.WaitResult, Session.ElapsedMs, Session.Polls);
    VOID *Interface;
    EFI_STATUS Dependency = gBS->LocateProtocol (&mTransportGuid, NULL, &Interface);
    UnicodeSPrint (Glink, sizeof Glink, L"GLINK transport protocol: %r", Dependency);
    Dependency = gBS->LocateProtocol (&mPilGuid, NULL, &Interface);
    UnicodeSPrint (Pil, sizeof Pil, L"PIL protocol: %r (service state unverified)", Dependency);
    Dependency = gBS->LocateProtocol (&gChargerExProtocolGuid, NULL, &Interface);
    UnicodeSPrint (Charger, sizeof Charger, L"ChargerEx protocol: %r", Dependency);
    UnicodeSPrint (Version, sizeof Version, L"UCSI version: 0x%04x", Session.Version);
    UnicodeSPrint (Caps, sizeof Caps, L"Caps %s: ports %u, SET_CCOM %u", Session.CapsValid ? L"valid" : L"unverified",
                  Session.ConnectorCount, Session.Ccom);
    UnicodeSPrint (Modes, sizeof Modes, L"Supported modes 0x%02x, power flags 0x%02x", Session.PortModes, Session.PortFlags);
    UnicodeSPrint (Result, sizeof Result, L"Last action: %r", Session.Result);
    UnicodeSPrint (Last, sizeof Last, L"Cmd 0x%lx, CCI 0x%08x", Session.Command, Session.CommandCci);
    if (Session.PortStatusValid) {
      UnicodeSPrint (Attachment, sizeof Attachment, L"Sample: connected %u, source %u, partner %u",
                    !!(Session.PortStatus & BIT3), !!(Session.PortStatus & BIT4), Session.PortStatus >> 13);
    } else {
      UnicodeSPrint (Attachment, sizeof Attachment, L"Connector status: query required");
    }
    if (Session.ErrorValid) {
      UnicodeSPrint (Error, sizeof Error, L"PPM errors: 0x%04x", Session.ErrorBits);
    } else {
      UnicodeSPrint (Error, sizeof Error, L"PPM errors: query required");
    }
    UnicodeSPrint (Flags, sizeof Flags, L"Done %u, busy %u, error %u, unsupported %u",
                  !!(Session.CommandCci & CCI_COMPLETE), !!(Session.CommandCci & CCI_BUSY),
                  !!(Session.CommandCci & CCI_ERROR), !!(Session.CommandCci & CCI_UNSUPPORTED));
    UnicodeSPrint (Live, sizeof Live, L"Latest CCI: 0x%08x", Session.LiveCci);
    UnicodeSPrint (Ack, sizeof Ack, L"Command ACK: %r", Session.AckResult);
    UnicodeSPrint (Length, sizeof Length, L"MESSAGE_IN: %u bytes (hex below)", Session.MessageSize);
    MessageHex (Message[0], sizeof Message[0], Session.Message);
    MessageHex (Message[1], sizeof Message[1], Session.Message + 8);
    Selected = ChooseList (L"UCSI experimental", Rows, ARRAY_SIZE (Rows), Selected);
    if (Selected == Back || Selected == MAX_UINTN) {
      return;
    }
    UINT8 Buffer[UCSI_SIZE];
    switch (Selected) {
      case Open:
        Session.Result = OpenChannel (&Session);
        break;
      case State:
        Session.Result = CheckChannel (&Session);
        break;
      case DirectRead:
        CheckChannel (&Session);
        Session.Result = ReadTransport (&Session, Buffer);
        break;
      case Read:
        Session.Result = ReadUcsi (&Session, Buffer);
        break;
      case Initialize:
        if (ChooseList (L"Reset Type-C policy / connection?", Confirm, ARRAY_SIZE (Confirm), 0) == 1) {
          Session.CapsValid = FALSE;
          Session.PortStatusValid = FALSE;
          Session.ErrorValid = FALSE;
          Session.Result = CommandUcsi (&Session, 1);
          if (!EFI_ERROR (Session.Result)) {
            // Enable command completion notifications after PPM_RESET.
            Session.Result = CommandUcsi (&Session, 0x05ULL | BIT16);
          }
        }
        break;
      case Capabilities:
        Session.Result = QueryCapabilities (&Session);
        break;
      case Connector:
        Session.Connector = Session.Connector < Session.ConnectorCount ? Session.Connector + 1 : 1;
        Session.CapsValid = FALSE;
        Session.PortStatusValid = FALSE;
        break;
      case PortStatus:
        Session.Result = CommandUcsi (&Session, 0x12ULL | ((UINT64)Session.Connector << 16));
        break;
      case Errors:
        Session.Result = CommandUcsi (&Session, 0x13);
        break;
      case Drp:
      case Source:
      case Sink:
        if (ChooseList (Rows[Selected], Confirm, ARRAY_SIZE (Confirm), 0) == 1) {
          Session.PortStatusValid = FALSE;
          UINTN Mode = Selected == Drp ? 4 : Selected == Source ? 1 : 2;
          Session.Result = SetCcMode (&Session, Mode);
        }
        break;
      default:
        continue;
    }
    SetMenuStatus (L"UCSI: %r", Session.Result);
  }
#else
  SetMenuStatus (L"UCSI: PMIC GLINK driver ABI unverified");
#endif
}
