// SPDX-License-Identifier: BSD-2-Clause
#include "BootMenu.h"

#include <Library/BaseLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/PlatformBootManagerLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Guid/EventGroup.h>

STATIC VOID
PowerMenu (VOID)
{
  STATIC CONST CHAR16 *CONST Actions[] = { L"Back", L"Reboot", L"Power off" };
  STATIC CONST CHAR16 *CONST Confirm[] = { L"Cancel", L"Confirm" };
  UINTN Selected = 0;

  for (;;) {
    UINTN Action = ChooseList (L"Power", Actions, ARRAY_SIZE (Actions), Selected);
    if (Action == 0 || Action == MAX_UINTN) {
      return;
    }
    Selected = Action;
    if (ChooseList (Action == 1 ? L"Reboot the device?" : L"Power off the device?",
                    Confirm, ARRAY_SIZE (Confirm), 0) == 1) {
      gRT->ResetSystem (Action == 1 ? EfiResetCold : EfiResetShutdown, EFI_SUCCESS, 0, NULL);
      SetMenuStatus (L"Could not reset the device");
    }
  }
}

STATIC VOID
SystemInfo (VOID)
{
  CHAR16 Slot[48];
  CHAR16 Firmware[100];
  CHAR16 Active = ActiveSlot ();
  if (Active == 0) {
    UnicodeSPrint (Slot, sizeof Slot, L"Android slot unavailable");
  } else {
    UnicodeSPrint (Slot, sizeof Slot, L"Active: %c   boot storage: %c", Active, Active == L'a' ? L'b' : L'a');
  }
  UnicodeSPrint (Firmware, sizeof Firmware, L"UEFI %u.%02u", gST->Hdr.Revision >> 16,
                 gST->Hdr.Revision & 0xFFFF);

  CONST CHAR16 *CONST Rows[] = {
    L"Back", L"USB diagnostics", L"OnePlus 13 (dodge)", L"Qualcomm SM8750", Slot, Firmware
  };
  UINTN Selection = 0;
  do {
    Selection = ChooseList (L"System information", Rows, ARRAY_SIZE (Rows), Selection);
    if (Selection == 1) {
      ShowUsbDiagnostics ();
    }
  } while (Selection != 0 && Selection != MAX_UINTN);
}

VOID EFIAPI
PlatformBootManagerBdsEntry (VOID)
{
  DeviceBootManagerBdsEntry ();
}

VOID EFIAPI
PlatformBootManagerBeforeConsole (VOID)
{
  STATIC CONST CHAR16 *CONST Entries[] = {
    L"Boot Android", L"Boot recovery", L"Boot temporary image from USB", L"System information", L"Reboot / power off"
  };

  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  if (EFI_ERROR (ScreenInit ())) {
    CpuDeadLoop ();
  }

  EFI_STATUS HandoffStatus = AndroidInit ();
  EfiEventGroupSignal (&gEfiEndOfDxeEventGroupGuid);
  EfiBootManagerDispatchDeferredImages ();

  UINTN Selected = 0;
  UINT32 TimeoutSeconds = 10;
  for (;;) {
    UINTN Action = ChooseListWithTimeout (L"OnePlus 13 boot menu", Entries, ARRAY_SIZE (Entries),
                                         Selected, TimeoutSeconds);
    TimeoutSeconds = 0;
    if (Action == MAX_UINTN) {
      continue;
    }
    Selected = Action;
    if (Action == 0 || Action == 1) {
      EFI_STATUS Status = HandoffStatus;
      if (!EFI_ERROR (Status)) {
        BootLog (L"Connecting storage drivers");
        EfiBootManagerConnectAll ();
        Status = BootAndroid (Action == 1, NULL, 0);
      }
      SetMenuStatus (L"%s: %r", Action == 1 ? L"Recovery" : L"Android", Status);
    } else if (Action == 2) {
      BrowseUsb ();
    } else if (Action == 3) {
      SystemInfo ();
    } else {
      PowerMenu ();
    }
  }
}

// The menu takes over before BDS connects the graphical console.
VOID EFIAPI PlatformBootManagerAfterConsole (VOID) {}
VOID EFIAPI PlatformBootManagerWaitCallback (UINT16 TimeoutRemain) {}
VOID EFIAPI PlatformBootManagerUnableToBoot (VOID) {}
VOID EFIAPI PlatformBootManagerProcessBootCompletion (EFI_BOOT_MANAGER_LOAD_OPTION *BootOption) {}
VOID EFIAPI PlatformBootManagerPriorityBoot (UINT16 **BootNext) {}
VOID EFIAPI PlatformBootManagerDeadloop (VOID) {}
VOID EFIAPI PlatformBootManagerOnDemandConInConnect (VOID) {}
