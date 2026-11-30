// SPDX-License-Identifier: BSD-2-Clause
#include "BootMenu.h"

#include <Guid/FileInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/Usb2HostController.h>
#include <Protocol/UsbFunctionIo.h>
#include <Protocol/UsbIo.h>

#define MAX_IMAGE_SIZE (128 * 1024 * 1024)
#define MAX_DIR_ENTRIES 4096

extern EFI_GUID gUsbControllerInitGuid;

typedef struct {
  CHAR16 Name[256];
  BOOLEAN Directory;
} ENTRY;

typedef struct {
  EFI_FILE_PROTOCOL *Directory;
  ENTRY *Entries;
  UINTN Count;
} DIRECTORY;

BOOLEAN
OnUsb (EFI_HANDLE Handle)
{
  EFI_DEVICE_PATH_PROTOCOL *Path = DevicePathFromHandle (Handle);
  while (Path != NULL && !IsDevicePathEnd (Path)) {
    if (DevicePathType (Path) == MESSAGING_DEVICE_PATH &&
        (DevicePathSubType (Path) == MSG_USB_DP || DevicePathSubType (Path) == MSG_USB_CLASS_DP ||
         DevicePathSubType (Path) == MSG_USB_WWID_DP)) {
      return TRUE;
    }
    Path = NextDevicePathNode (Path);
  }
  return FALSE;
}

STATIC VOID
ConnectUsb (VOID)
{
  STATIC BOOLEAN UsbInitSignaled;
  // The menu replaces the stock BDS path that signals this event.
  if (!UsbInitSignaled) {
    EFI_STATUS Status = EfiEventGroupSignal (&gUsbControllerInitGuid);
    if (EFI_ERROR (Status)) {
      SetMenuStatus (L"USB init event: %r", Status);
    } else {
      UsbInitSignaled = TRUE;
    }
  }
  EfiBootManagerConnectAll ();
}

STATIC VOID
FormatUsbStage (CHAR16 *Line, UINTN LineSize, CONST CHAR16 *Label, EFI_GUID *Protocol, BOOLEAN UsbPathOnly)
{
  EFI_HANDLE *Handles;
  UINTN HandleCount;
  EFI_STATUS Status = gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &HandleCount, &Handles);
  if (Status == EFI_NOT_FOUND) {
    UnicodeSPrint (Line, LineSize, L"%s: 0", Label);
    return;
  }
  if (EFI_ERROR (Status)) {
    UnicodeSPrint (Line, LineSize, L"%s: %r", Label, Status);
    return;
  }

  UINT32 Count = 0;
  for (UINTN Index = 0; Index < HandleCount; ++Index) {
    if (!UsbPathOnly || OnUsb (Handles[Index])) {
      ++Count;
    }
  }
  FreePool (Handles);
  UnicodeSPrint (Line, LineSize, L"%s: %u", Label, Count);
}

VOID
ShowUsbDiagnostics (VOID)
{
  CHAR16 Title[96], Host[96], Interfaces[96], Blocks[96], Volumes[96];
  CONST CHAR16 *CONST Rows[] = { L"Back", L"Rescan USB", Host, Interfaces, Blocks, Volumes };
  UINTN Selected = 0;

  for (;;) {
    ConnectUsb ();
    FormatUsbStage (Title, sizeof Title, L"USB diagnostics - USB Function I/O",
                    &gEfiUsbFunctionIoProtocolGuid, FALSE);
    FormatUsbStage (Host, sizeof Host, L"USB2 host controllers", &gEfiUsb2HcProtocolGuid, FALSE);
    FormatUsbStage (Interfaces, sizeof Interfaces, L"USB I/O interfaces", &gEfiUsbIoProtocolGuid, FALSE);
    FormatUsbStage (Blocks, sizeof Blocks, L"USB Block I/O handles", &gEfiBlockIoProtocolGuid, TRUE);
    FormatUsbStage (Volumes, sizeof Volumes, L"USB FAT volumes", &gEfiSimpleFileSystemProtocolGuid, TRUE);

    do {
      Selected = ChooseList (Title, Rows, ARRAY_SIZE (Rows), Selected);
      if (Selected == 0 || Selected == MAX_UINTN) {
        return;
      }
    } while (Selected != 1);
  }
}

STATIC BOOLEAN
IsImage (CONST CHAR16 *Name)
{
  UINTN Length = StrLen (Name);
  return Length > 4 && Name[Length - 4] == L'.' &&
         (Name[Length - 3] | 32) == L'i' && (Name[Length - 2] | 32) == L'm' &&
         (Name[Length - 1] | 32) == L'g';
}

STATIC EFI_STATUS
OpenDirectory (EFI_FILE_PROTOCOL *Directory, DIRECTORY *Contents)
{
  Contents->Directory = Directory;
  Contents->Count = 0;
  Contents->Entries = AllocatePool (MAX_DIR_ENTRIES * sizeof (ENTRY));
  if (Contents->Entries == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  EFI_STATUS Status = EFI_SUCCESS;
  while (Contents->Count < MAX_DIR_ENTRIES) {
    UINT64 Data[80];
    EFI_FILE_INFO *Info = (EFI_FILE_INFO *)Data;
    UINTN Size = sizeof Data;
    Status = Directory->Read (Directory, &Size, Info);
    if (EFI_ERROR (Status) || Size == 0) {
      break;
    }
    if (Size < OFFSET_OF (EFI_FILE_INFO, FileName) + sizeof (CHAR16) ||
        Size > sizeof Data || Size % sizeof (CHAR16) != 0) {
      return EFI_VOLUME_CORRUPTED;
    }
    ((CHAR16 *)Data)[Size / sizeof (CHAR16) - 1] = 0;
    UINTN Length = StrLen (Info->FileName);
    BOOLEAN IsDirectory = (Info->Attribute & EFI_FILE_DIRECTORY) != 0;
    if (Length == 0 || Length > 255 || StrCmp (Info->FileName, L".") == 0 ||
        StrCmp (Info->FileName, L"..") == 0 || (!IsDirectory && !IsImage (Info->FileName))) {
      continue;
    }

    ENTRY *Entry = &Contents->Entries[Contents->Count++];
    CopyMem (Entry->Name, Info->FileName, (Length + 1) * sizeof (CHAR16));
    Entry->Directory = IsDirectory;
  }
  if (Contents->Count == MAX_DIR_ENTRIES) {
    SetMenuStatus (L"Showing first %u matching entries", MAX_DIR_ENTRIES);
  }
  return Status;
}

STATIC CONST CHAR16 *
EntryLabel (VOID *Context, UINTN Index)
{
  STATIC CHAR16 Label[260];
  DIRECTORY *Contents = Context;
  if (Index == 0) {
    return L"..";
  }

  ENTRY *Entry = &Contents->Entries[Index - 1];
  UnicodeSPrint (Label, sizeof Label, Entry->Directory ? L"[%s]" : L"%s", Entry->Name);
  return Label;
}

STATIC EFI_STATUS
BootFile (EFI_FILE_PROTOCOL *Directory, CONST CHAR16 *Name)
{
  BootLog (L"Reading USB image %s", Name);
  EFI_FILE_PROTOCOL *File;
  EFI_STATUS Status = Directory->Open (Directory, &File, (CHAR16 *)Name, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  UINT64 Data[80];
  EFI_FILE_INFO *Info = (EFI_FILE_INFO *)Data;
  UINTN Size = sizeof Data;
  VOID *Image = NULL;
  Status = File->GetInfo (File, &gEfiFileInfoGuid, &Size, Info);
  if (!EFI_ERROR (Status)) {
    if (Info->FileSize < 4096 || Info->FileSize > MAX_IMAGE_SIZE) {
      Status = EFI_BAD_BUFFER_SIZE;
    } else {
      Size = (UINTN)Info->FileSize;
      Image = AllocatePool (Size);
      if (Image == NULL) {
        Status = EFI_OUT_OF_RESOURCES;
      } else {
        UINTN Read = Size;
        Status = File->Read (File, &Read, Image);
        if (!EFI_ERROR (Status) && Read != Size) {
          Status = EFI_END_OF_FILE;
        }
      }
    }
  }
  File->Close (File);

  if (!EFI_ERROR (Status)) {
    Status = BootAndroid (FALSE, Image, Size);
  }
  if (Image != NULL) {
    FreePool (Image);
  }
  return Status;
}

STATIC VOID
BrowseDirectory (EFI_FILE_PROTOCOL *Directory, CONST CHAR16 *Name, UINTN Depth)
{
  DIRECTORY Contents;
  EFI_STATUS Status = OpenDirectory (Directory, &Contents);
  if (EFI_ERROR (Status)) {
    SetMenuStatus (L"Directory: %r", Status);
  } else {
    UINTN Selected = 0;
    for (;;) {
      Selected = MenuChoose (Name, Contents.Count + 1, EntryLabel, &Contents, Selected);
      if (Selected == 0 || Selected == MAX_UINTN) {
        break;
      }

      ENTRY *Entry = &Contents.Entries[Selected - 1];
      if (!Entry->Directory) {
        Status = BootFile (Directory, Entry->Name);
      } else if (Depth < 32) {
        EFI_FILE_PROTOCOL *Child;
        Status = Directory->Open (Directory, &Child, Entry->Name, EFI_FILE_MODE_READ, 0);
        if (!EFI_ERROR (Status)) {
          BrowseDirectory (Child, Entry->Name, Depth + 1);
          Child->Close (Child);
        }
      } else {
        Status = EFI_OUT_OF_RESOURCES;
      }
      if (EFI_ERROR (Status)) {
        SetMenuStatus (L"%s: %r", Entry->Name, Status);
      }
    }
  }
  if (Contents.Entries != NULL) {
    FreePool (Contents.Entries);
  }
}

STATIC CONST CHAR16 *
VolumeLabel (VOID *Context, UINTN Index)
{
  STATIC CHAR16 Label[32];
  if (Index < 2) {
    return Index == 0 ? L"Back" : L"Rescan USB";
  }
  UnicodeSPrint (Label, sizeof Label, L"USB volume %u", (UINT32)(Index - 1));
  return Label;
}

VOID
BrowseUsb (VOID)
{
  for (;;) {
    ConnectUsb ();
    UINTN Count = 0;
    EFI_HANDLE *Handles = NULL;
    gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);

    UINTN UsbCount = 0;
    for (UINTN Index = 0; Index < Count; ++Index) {
      if (OnUsb (Handles[Index])) {
        Handles[UsbCount++] = Handles[Index];
      }
    }

    VOID *Host;
    CONST CHAR16 *Title = L"USB boot image";
    if (UsbCount == 0) {
      Title = EFI_ERROR (gBS->LocateProtocol (&gEfiUsb2HcProtocolGuid, NULL, &Host))
              ? L"USB host unavailable" : L"No USB FAT volumes";
    }
    UINTN Choice = MenuChoose (Title, UsbCount + 2, VolumeLabel, NULL, 0);
    if (Choice >= 2 && Choice != MAX_UINTN) {
      EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *FileSystem;
      EFI_FILE_PROTOCOL *Root;
      EFI_STATUS Status = gBS->HandleProtocol (Handles[Choice - 2], &gEfiSimpleFileSystemProtocolGuid,
                                               (VOID **)&FileSystem);
      if (!EFI_ERROR (Status)) {
        Status = FileSystem->OpenVolume (FileSystem, &Root);
        if (!EFI_ERROR (Status)) {
          BrowseDirectory (Root, L"USB root", 0);
          Root->Close (Root);
        }
      }
      if (EFI_ERROR (Status)) {
        SetMenuStatus (L"USB volume: %r", Status);
      }
    }
    if (Handles != NULL) {
      FreePool (Handles);
    }
    if (Choice == 0 || Choice == MAX_UINTN) {
      return;
    }
  }
}
