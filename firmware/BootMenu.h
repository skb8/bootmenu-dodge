// SPDX-License-Identifier: BSD-2-Clause
#ifndef DODGE_BOOT_MENU_H
#define DODGE_BOOT_MENU_H

#include <Uefi.h>

typedef CONST CHAR16 *(*MENU_LABEL)(VOID *Context, UINTN Index);

EFI_STATUS ScreenInit (VOID);
VOID BootLog (CONST CHAR16 *Format, ...);
VOID SetMenuStatus (CONST CHAR16 *Format, ...);
VOID ShowProgress (CONST CHAR16 *Title, CONST CHAR16 *CONST *Rows, UINTN Count);
UINTN MenuChoose (CONST CHAR16 *Title, UINTN Count, MENU_LABEL Label, VOID *Context, UINTN Selected);
UINTN ChooseList (CONST CHAR16 *Title, CONST CHAR16 *CONST *Labels, UINTN Count, UINTN Selected);
UINTN ChooseListWithTimeout (CONST CHAR16 *Title, CONST CHAR16 *CONST *Labels, UINTN Count,
                            UINTN Selected, UINT32 TimeoutSeconds);

VOID BrowseUsb (VOID);
VOID ShowUsbDiagnostics (VOID);
VOID ShowUcsiDiagnostics (VOID);
BOOLEAN OnUsb (EFI_HANDLE Handle);

EFI_STATUS AndroidInit (VOID);
CHAR16 ActiveSlot (VOID);
EFI_STATUS BootAndroid (BOOLEAN Recovery, CONST VOID *FileImage, UINTN FileSize);

EFI_STATUS ExpandKernel (CONST UINT8 *Input, UINTN InputSize, UINT8 *Output, UINTN *OutputSize);
VOID EFIAPI EnterKernel (UINTN Address, UINTN DeviceTree);

#endif
