// SPDX-License-Identifier: BSD-2-Clause
#include "BootMenu.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DiskIo.h>
#include <Protocol/PartitionInfo.h>

#define HANDOFF_ADDRESS 0xA7400000ULL
#define KERNEL_BASE     0xA8000000ULL
#define DT_ADDRESS      0xAF000000ULL
#define INITRD_ADDRESS  0xB0000000ULL
#define WINDOW_END      0xB8000000ULL
#define DT_CAPACITY     (2 * 1024 * 1024)
#define BOOT_PAGE       4096
#define MAX_BOOT_IMAGE  (128 * 1024 * 1024)
#define CMDLINE_SIZE    1536
#define BOOTCONFIG_MAGIC "#BOOTCONFIG\n"
#define SLOT_KEY        "androidboot.slot_suffix"
#define NORMAL_KEY      "androidboot.force_normal_boot"

typedef struct {
  EFI_DISK_IO_PROTOCOL *Io;
  UINT32 MediaId;
  UINT64 Size;
} PARTITION;

typedef struct {
  CONST UINT8 *Kernel;
  UINTN KernelSize;
  CONST UINT8 *Ramdisk;
  UINTN RamdiskSize;
  CHAR8 Cmdline[CMDLINE_SIZE + 1];
} BOOT_IMAGE;

STATIC CONST VOID *mAblFdt;
STATIC CONST UINT8 *mInitrd;
STATIC UINTN mInitrdSize;
STATIC CONST CHAR8 *mBootConfig;
STATIC UINTN mBootConfigSize;
STATIC CHAR16 mSlot;

STATIC UINT32
Le32 (CONST VOID *Buffer)
{
  return ReadUnaligned32 ((CONST UINT32 *)Buffer);
}

STATIC UINTN
Align (UINTN Size, UINTN Page)
{
  return (Size + Page - 1) & ~(Page - 1);
}

STATIC BOOLEAN
InWindow (UINT64 Address, UINT64 Size)
{
  return Address >= KERNEL_BASE && Address < WINDOW_END && Size <= WINDOW_END - Address;
}

STATIC UINT32
BootConfigSum (CONST UINT8 *Data, UINTN Size)
{
  UINT32 Sum = 0;
  for (UINTN Index = 0; Index < Size; ++Index) {
    Sum += Data[Index];
  }
  return Sum;
}

STATIC BOOLEAN
IsSpace (CHAR8 Character)
{
  return Character == ' ' || Character == '\t' || Character == '\r';
}

STATIC CHAR16
SlotIn (CONST CHAR8 *Text, UINTN Length)
{
  CONST UINTN KeyLength = sizeof (SLOT_KEY) - 1;
  for (UINTN Index = 0; Index + KeyLength < Length; ++Index) {
    if ((Index != 0 && !IsSpace (Text[Index - 1]) && Text[Index - 1] != '\n') ||
        CompareMem (Text + Index, SLOT_KEY, KeyLength) != 0) {
      continue;
    }
    UINTN Pos = Index + KeyLength;
    while (Pos < Length && IsSpace (Text[Pos])) {
      ++Pos;
    }
    if (Pos == Length || Text[Pos++] != '=') {
      continue;
    }
    while (Pos < Length && IsSpace (Text[Pos])) {
      ++Pos;
    }
    if (Pos < Length && Text[Pos] == '"') {
      ++Pos;
    }
    if (Pos + 1 < Length && Text[Pos] == '_' && (Text[Pos + 1] == 'a' || Text[Pos + 1] == 'b') &&
        (Pos + 2 == Length || IsSpace (Text[Pos + 2]) || Text[Pos + 2] == '"' ||
         Text[Pos + 2] == '\n' || Text[Pos + 2] == 0)) {
      return (CHAR16)Text[Pos + 1];
    }
  }
  return 0;
}

STATIC CONST CHAR8 *
BootArgs (CONST VOID *Fdt, INT32 Chosen, UINTN *Size)
{
  INT32 Length;
  CONST CHAR8 *Args = FdtGetProp (Fdt, Chosen, "bootargs", &Length);
  if (Args == NULL || Length <= 0 || Args[Length - 1] != 0) {
    *Size = 0;
    return "";
  }
  *Size = AsciiStrLen (Args);
  return Args;
}

STATIC UINT64
FdtAddress (CONST VOID *Fdt, INT32 Node, CONST CHAR8 *Name)
{
  INT32 Length;
  CONST VOID *Value = FdtGetProp (Fdt, Node, Name, &Length);
  if (Value != NULL && Length == 8) {
    return SwapBytes64 (ReadUnaligned64 (Value));
  }
  if (Value != NULL && Length == 4) {
    return SwapBytes32 (Le32 (Value));
  }
  return 0;
}

EFI_STATUS
AndroidInit (VOID)
{
  UINT64 Address = *(volatile UINT64 *)(UINTN)HANDOFF_ADDRESS;
  if (!InWindow (Address, sizeof (FDT_HEADER)) || (Address & 7) != 0) {
    return EFI_NOT_FOUND;
  }
  CONST VOID *Fdt = (CONST VOID *)(UINTN)Address;
  if (FdtCheckHeader (Fdt) != 0 || FdtTotalSize (Fdt) > DT_CAPACITY ||
      !InWindow (Address, FdtTotalSize (Fdt))) {
    return EFI_COMPROMISED_DATA;
  }

  INT32 Chosen = FdtPathOffset (Fdt, "/chosen");
  if (Chosen < 0) {
    return EFI_NOT_FOUND;
  }

  UINT64 Start = FdtAddress (Fdt, Chosen, "linux,initrd-start");
  UINT64 End = FdtAddress (Fdt, Chosen, "linux,initrd-end");
  if (End <= Start || !InWindow (Start, End - Start)) {
    return EFI_COMPROMISED_DATA;
  }

  mInitrd = (CONST UINT8 *)(UINTN)Start;
  mInitrdSize = (UINTN)(End - Start);
  UINTN MagicSize = sizeof (BOOTCONFIG_MAGIC) - 1;
  if (mInitrdSize >= MagicSize + 8 &&
      CompareMem (mInitrd + mInitrdSize - MagicSize, BOOTCONFIG_MAGIC, MagicSize) == 0) {
    CONST UINT8 *Trailer = mInitrd + mInitrdSize - MagicSize - 8;
    UINT32 Size = Le32 (Trailer);
    if (Size > (UINTN)(Trailer - mInitrd) || BootConfigSum (Trailer - Size, Size) != Le32 (Trailer + 4)) {
      return EFI_CRC_ERROR;
    }
    mBootConfig = (CONST CHAR8 *)(Trailer - Size);
    mBootConfigSize = Size;
    mInitrdSize = (UINTN)(Trailer - Size - mInitrd);
  }

  UINTN ArgsLength;
  CONST CHAR8 *Args = BootArgs (Fdt, Chosen, &ArgsLength);
  CHAR16 Slot = SlotIn (Args, ArgsLength);
  CHAR16 ConfigSlot = SlotIn (mBootConfig, mBootConfigSize);
  if (ConfigSlot != 0 && Slot != 0 && ConfigSlot != Slot) {
    return EFI_COMPROMISED_DATA;
  }
  mSlot = ConfigSlot != 0 ? ConfigSlot : Slot;
  if (mSlot == 0) {
    return EFI_NOT_FOUND;
  }
  mAblFdt = Fdt;
  return EFI_SUCCESS;
}

CHAR16
ActiveSlot (VOID)
{
  return mSlot;
}

STATIC EFI_STATUS
FindPartition (CONST CHAR16 *Name, PARTITION *Partition)
{
  EFI_HANDLE *Handles;
  UINTN Count;
  EFI_STATUS Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPartitionInfoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = EFI_NOT_FOUND;
  for (UINTN Index = 0; Index < Count; ++Index) {
    EFI_PARTITION_INFO_PROTOCOL *Info;
    EFI_BLOCK_IO_PROTOCOL *Block;
    EFI_DISK_IO_PROTOCOL *Disk;
    EFI_HANDLE Handle = Handles[Index];

    if (OnUsb (Handle) ||
        EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiPartitionInfoProtocolGuid, (VOID **)&Info)) ||
        Info->Type != PARTITION_TYPE_GPT) {
      continue;
    }
    CHAR16 Label[ARRAY_SIZE (Info->Info.Gpt.PartitionName) + 1];
    CopyMem (Label, Info->Info.Gpt.PartitionName, sizeof (Info->Info.Gpt.PartitionName));
    Label[ARRAY_SIZE (Label) - 1] = 0;
    if (StrCmp (Label, Name) != 0 ||
        EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiBlockIoProtocolGuid, (VOID **)&Block)) ||
        EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDiskIoProtocolGuid, (VOID **)&Disk)) ||
        Block->Media->RemovableMedia || !Block->Media->MediaPresent ||
        Block->Media->BlockSize == 0 || Block->Media->LastBlock >= MAX_UINT64 / Block->Media->BlockSize) {
      continue;
    }
    if (Status == EFI_SUCCESS) {
      Status = EFI_NO_MAPPING;
      break;
    }
    Partition->Io = Disk;
    Partition->MediaId = Block->Media->MediaId;
    Partition->Size = (Block->Media->LastBlock + 1) * Block->Media->BlockSize;
    Status = EFI_SUCCESS;
  }
  FreePool (Handles);
  return Status;
}

STATIC EFI_STATUS
ReadPartition (PARTITION *Partition, UINTN Offset, UINTN Size, VOID *Data)
{
  if (Offset > Partition->Size || Size > Partition->Size - Offset) {
    return EFI_BAD_BUFFER_SIZE;
  }
  UINT8 *Buffer = Data;
  while (Size != 0) {
    UINTN Chunk = MIN (Size, 4 * 1024 * 1024);
    BootLog (L"  ReadDisk: offset 0x%lx, %lu bytes", (UINT64)Offset, (UINT64)Chunk);
    EFI_STATUS Status = Partition->Io->ReadDisk (Partition->Io, Partition->MediaId, Offset, Chunk, Buffer);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Offset += Chunk;
    Buffer += Chunk;
    Size -= Chunk;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
BootLayout (CONST UINT8 *Header, UINTN Available, BOOT_IMAGE *Image, UINTN *End)
{
  if (Available < BOOT_PAGE || CompareMem (Header, "ANDROID!", 8) != 0) {
    return EFI_UNSUPPORTED;
  }
  UINT32 Version = Le32 (Header + 40);
  UINT32 HeaderSize = Le32 (Header + 20);
  if (Version < 3 || Version > 4 || HeaderSize != (Version == 4 ? 1584 : 1580)) {
    return EFI_UNSUPPORTED;
  }

  Image->KernelSize = Le32 (Header + 8);
  Image->RamdiskSize = Le32 (Header + 12);
  if (Image->KernelSize > MAX_BOOT_IMAGE || Image->RamdiskSize > MAX_BOOT_IMAGE) {
    return EFI_BAD_BUFFER_SIZE;
  }
  *End = BOOT_PAGE + Align (Image->KernelSize, BOOT_PAGE) + Image->RamdiskSize;
  if (*End > MAX_BOOT_IMAGE) {
    return EFI_BAD_BUFFER_SIZE;
  }

  CopyMem (Image->Cmdline, Header + 44, CMDLINE_SIZE);
  Image->Cmdline[CMDLINE_SIZE] = 0;
  return EFI_SUCCESS;
}

STATIC VOID
SetBootPointers (CONST UINT8 *Data, BOOT_IMAGE *Image)
{
  Image->Kernel = Data + BOOT_PAGE;
  Image->Ramdisk = Image->Kernel + Align (Image->KernelSize, BOOT_PAGE);
}

STATIC EFI_STATUS
LoadBootPartition (CONST CHAR16 *Name, BOOT_IMAGE *Image, VOID **Buffer)
{
  PARTITION Partition;
  BootLog (L"Locating GPT partition %s", Name);
  EFI_STATUS Status = FindPartition (Name, &Partition);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  UINT8 FirstPage[BOOT_PAGE];
  Status = ReadPartition (&Partition, 0, sizeof FirstPage, FirstPage);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  UINTN Size;
  BootLog (L"Parsing %s boot header", Name);
  Status = BootLayout (FirstPage, sizeof FirstPage, Image, &Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BootLog (L"Allocating %s buffer (%lu bytes)", Name, (UINT64)Size);
  *Buffer = AllocatePool (Size);
  if (*Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Status = ReadPartition (&Partition, 0, Size, *Buffer);
  if (!EFI_ERROR (Status)) {
    SetBootPointers (*Buffer, Image);
  }
  return Status;
}

STATIC EFI_STATUS
LoadVendorRamdisk (UINT8 **Data, UINTN *Size)
{
  CHAR16 Name[] = L"vendor_boot_a";
  Name[ARRAY_SIZE (Name) - 2] = mSlot;
  PARTITION Partition;
  EFI_STATUS Status = FindPartition (Name, &Partition);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BootLog (L"Reading %s header", Name);
  UINT8 Header[2128];
  Status = ReadPartition (&Partition, 0, sizeof Header, Header);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  UINT32 Version = Le32 (Header + 8);
  UINT32 Page = Le32 (Header + 12);
  UINT32 HeaderSize = Le32 (Header + 2096);
  *Size = Le32 (Header + 24);
  if (CompareMem (Header, "VNDRBOOT", 8) != 0 || Version < 3 || Version > 4 ||
      HeaderSize != (Version == 4 ? 2128 : 2112) ||
      Page < 4096 || Page > 65536 || (Page & (Page - 1)) != 0 || *Size > MAX_BOOT_IMAGE) {
    return EFI_UNSUPPORTED;
  }
  if (*Size == 0) {
    return EFI_SUCCESS;
  }
  BootLog (L"Allocating vendor ramdisk (%lu bytes)", (UINT64)*Size);
  *Data = AllocatePool (*Size);
  if (*Data == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  // Recovery uses the complete vendor ramdisk, including recovery fragments.
  return ReadPartition (&Partition, Align (HeaderSize, Page), *Size, *Data);
}

STATIC UINTN
RecoveryConfig (CHAR8 *Output)
{
  UINTN Size = 0;
  for (UINTN Start = 0; Start < mBootConfigSize && mBootConfig[Start] != 0;) {
    UINTN End = Start;
    while (End < mBootConfigSize && mBootConfig[End] != '\n' && mBootConfig[End] != 0) {
      ++End;
    }
    UINTN Key = Start;
    while (Key < End && IsSpace (mBootConfig[Key])) {
      ++Key;
    }
    UINTN KeyLength = sizeof (NORMAL_KEY) - 1;
    if (End - Key <= KeyLength || CompareMem (mBootConfig + Key, NORMAL_KEY, KeyLength) != 0 ||
        (!IsSpace (mBootConfig[Key + KeyLength]) && mBootConfig[Key + KeyLength] != '=')) {
      CopyMem (Output + Size, mBootConfig + Start, End - Start);
      Size += End - Start;
      Output[Size++] = '\n';
    }
    Start = End + 1;
  }
  return Size;
}

STATIC VOID
NormalizeRecoveryArgs (CHAR8 *Args)
{
  UINTN KeyLength = sizeof (NORMAL_KEY) - 1;
  for (CHAR8 *Word = Args; *Word != 0;) {
    while (IsSpace (*Word)) {
      ++Word;
    }
    CHAR8 *End = Word;
    BOOLEAN Quoted = FALSE;
    while (*End != 0 && (!IsSpace (*End) || Quoted)) {
      if (*End == '"') {
        Quoted = !Quoted;
      }
      ++End;
    }
    if ((UINTN)(End - Word) > KeyLength && Word[KeyLength] == '=' &&
        CompareMem (Word, NORMAL_KEY, KeyLength) == 0) {
      SetMem (Word, End - Word, ' ');
    }
    Word = End;
  }
}

STATIC EFI_STATUS
BuildHandoff (BOOLEAN Recovery, CONST BOOT_IMAGE *Image, CONST UINT8 *BaseRamdisk, UINTN BaseSize,
              VOID **Tree, UINT8 **Ramdisk, UINTN *RamdiskSize)
{
  UINTN MagicSize = sizeof (BOOTCONFIG_MAGIC) - 1;
  UINTN PayloadSize = BaseSize + Image->RamdiskSize;
  UINTN Capacity = PayloadSize + mBootConfigSize + 1 + 3 + 8 + MagicSize;
  if (Capacity > WINDOW_END - INITRD_ADDRESS) {
    return EFI_BAD_BUFFER_SIZE;
  }

  BootLog (L"Allocating device tree buffer (%u bytes)", (UINT32)DT_CAPACITY);
  *Tree = AllocatePool (DT_CAPACITY);
  if (*Tree == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  BootLog (L"Allocating initramfs buffer (%lu bytes)", (UINT64)Capacity);
  *Ramdisk = AllocatePool (Capacity);
  if (*Ramdisk == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  if (BaseSize != 0) {
    BootLog (L"Copying base ramdisk (%lu bytes)", (UINT64)BaseSize);
    CopyMem (*Ramdisk, BaseRamdisk, BaseSize);
  }
  if (Image->RamdiskSize != 0) {
    BootLog (L"Appending image ramdisk (%lu bytes)", (UINT64)Image->RamdiskSize);
    CopyMem (*Ramdisk + BaseSize, Image->Ramdisk, Image->RamdiskSize);
  }

  UINTN FinalSize = PayloadSize;
  if (mBootConfigSize != 0) {
    UINT8 *Config = *Ramdisk + PayloadSize;
    UINTN ConfigSize = mBootConfigSize;
    BootLog (L"%s ABL bootconfig (%lu bytes)", Recovery ? L"Filtering" : L"Copying", (UINT64)ConfigSize);
    if (Recovery) {
      ConfigSize = RecoveryConfig ((CHAR8 *)Config);
    } else {
      CopyMem (Config, mBootConfig, ConfigSize);
    }
    if (ConfigSize != 0) {
      BootLog (L"Writing bootconfig trailer (%lu bytes before padding)", (UINT64)ConfigSize);
      UINTN Padding = Align (PayloadSize + ConfigSize + 8 + MagicSize, 4) -
                      (PayloadSize + ConfigSize + 8 + MagicSize);
      ZeroMem (Config + ConfigSize, Padding);
      ConfigSize += Padding;
      WriteUnaligned32 ((UINT32 *)(Config + ConfigSize), (UINT32)ConfigSize);
      WriteUnaligned32 ((UINT32 *)(Config + ConfigSize + 4), BootConfigSum (Config, ConfigSize));
      CopyMem (Config + ConfigSize + 8, BOOTCONFIG_MAGIC, MagicSize);
      FinalSize += ConfigSize + 8 + MagicSize;
    }
  }
  *RamdiskSize = FinalSize;

  BootLog (L"Opening ABL device tree at 0x%lx", (UINT64)(UINTN)mAblFdt);
  INT32 FdtStatus = FdtOpenInto (mAblFdt, *Tree, DT_CAPACITY);
  if (FdtStatus != 0) {
    BootLog (L"FdtOpenInto: %d", FdtStatus);
    return EFI_COMPROMISED_DATA;
  }
  BootLog (L"Locating /chosen");
  INT32 Chosen = FdtPathOffset (*Tree, "/chosen");
  if (Chosen < 0) {
    BootLog (L"FdtPathOffset: %d", Chosen);
    return EFI_COMPROMISED_DATA;
  }
  BootLog (L"Reading bootargs");
  UINTN BaseArgsSize;
  CONST CHAR8 *BaseArgs = BootArgs (*Tree, Chosen, &BaseArgsSize);
  CHAR8 Args[4096];
  if (BaseArgsSize + AsciiStrLen (Image->Cmdline) + 2 > sizeof Args) {
    return EFI_BAD_BUFFER_SIZE;
  }
  BootLog (L"Merging ABL and image bootargs");
  AsciiSPrint (Args, sizeof Args, "%a %a", BaseArgs, Image->Cmdline);
  if (Recovery) {
    BootLog (L"Applying recovery bootargs");
    NormalizeRecoveryArgs (Args);
  }

  BootLog (L"Writing /chosen/bootargs");
  FdtStatus = FdtSetProp (*Tree, Chosen, "bootargs", Args, (UINT32)AsciiStrSize (Args));
  if (FdtStatus == 0) {
    BootLog (L"Writing /chosen/linux,initrd-start");
    FdtStatus = FdtSetPropU64 (*Tree, Chosen, "linux,initrd-start", INITRD_ADDRESS);
  }
  if (FdtStatus == 0) {
    BootLog (L"Writing /chosen/linux,initrd-end");
    FdtStatus = FdtSetPropU64 (*Tree, Chosen, "linux,initrd-end", INITRD_ADDRESS + FinalSize);
  }
  if (FdtStatus == 0) {
    BootLog (L"Packing device tree");
    FdtStatus = FdtPack (*Tree);
  }
  if (FdtStatus != 0) {
    BootLog (L"Device tree error: %d", FdtStatus);
    return EFI_COMPROMISED_DATA;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ExitFirmware (VOID)
{
  EFI_MEMORY_DESCRIPTOR *Map = NULL;
  UINTN Size = 0;
  UINTN Capacity = 0;
  UINTN Key, DescriptorSize;
  UINT32 Version;
  EFI_STATUS Status;
  BOOLEAN AttemptedExit = FALSE;

  for (UINTN Attempt = 0; Attempt < 8; ++Attempt) {
    Size = Capacity;
    BootLog (L"Getting UEFI memory map (attempt %u)", (UINT32)(Attempt + 1));
    Status = gBS->GetMemoryMap (&Size, Map, &Key, &DescriptorSize, &Version);
    if (Status == EFI_BUFFER_TOO_SMALL) {
      if (AttemptedExit) {
        break;
      }
      if (Map != NULL) {
        FreePool (Map);
      }
      Capacity = Size + 16 * DescriptorSize;
      BootLog (L"Allocating memory map buffer (%lu bytes)", (UINT64)Capacity);
      Map = AllocatePool (Capacity);
      if (Map == NULL) {
        return EFI_OUT_OF_RESOURCES;
      }
      continue;
    }
    if (EFI_ERROR (Status)) {
      break;
    }
    BootLog (L"Calling ExitBootServices");
    AttemptedExit = TRUE;
    Status = gBS->ExitBootServices (gImageHandle, Key);
    if (Status != EFI_INVALID_PARAMETER) {
      break;
    }
  }
  if (AttemptedExit && EFI_ERROR (Status)) {
    // Firmware can partially shut down drivers on the first exit attempt.
    gRT->ResetSystem (EfiResetCold, Status, 0, NULL);
    CpuDeadLoop ();
  }
  if (EFI_ERROR (Status) && Map != NULL) {
    FreePool (Map);
  }
  return Status;
}

EFI_STATUS
BootAndroid (BOOLEAN Recovery, CONST VOID *FileImage, UINTN FileSize)
{
  if (mAblFdt == NULL) {
    return EFI_NOT_READY;
  }

  VOID *BootBuffer = NULL;
  VOID *RecoveryBuffer = NULL;
  UINT8 *VendorRamdisk = NULL;
  UINT8 *Kernel = NULL;
  VOID *Tree = NULL;
  UINT8 *Ramdisk = NULL;
  UINTN RamdiskSize = 0;
  CONST UINT8 *BaseRamdisk = mInitrd;
  UINTN BaseSize = mInitrdSize;
  BOOT_IMAGE Image;
  BOOT_IMAGE RecoveryImage;
  EFI_STATUS Status;

  if (FileImage != NULL) {
    BootLog (L"Checking the temporary Android boot image");
    UINTN Required;
    Status = BootLayout (FileImage, FileSize, &Image, &Required);
    if (!EFI_ERROR (Status) && Required > FileSize) {
      Status = EFI_BAD_BUFFER_SIZE;
    }
    if (!EFI_ERROR (Status)) {
      SetBootPointers (FileImage, &Image);
    }
  } else {
    if (Recovery) {
      CHAR16 Name[] = L"recovery_a";
      Name[ARRAY_SIZE (Name) - 2] = mSlot;
      BootLog (L"Reading %s", Name);
      Status = LoadBootPartition (Name, &RecoveryImage, &RecoveryBuffer);
      if (Status == EFI_NOT_FOUND) {
        BootLog (L"Reading recovery");
        Status = LoadBootPartition (L"recovery", &RecoveryImage, &RecoveryBuffer);
      }
      if (EFI_ERROR (Status)) {
        goto Done;
      }
      BootLog (L"Reading vendor_boot_%c ramdisk", mSlot);
      Status = LoadVendorRamdisk (&VendorRamdisk, &BaseSize);
      if (EFI_ERROR (Status)) {
        goto Done;
      }
      BaseRamdisk = VendorRamdisk;
    }

    if (Recovery && RecoveryImage.KernelSize != 0) {
      Image = RecoveryImage;
      Status = EFI_SUCCESS;
    } else {
      CHAR16 Name[] = L"boot_a";
      Name[ARRAY_SIZE (Name) - 2] = mSlot == L'a' ? L'b' : L'a';
      BootLog (L"Reading %s for active slot %c", Name, mSlot);
      Status = LoadBootPartition (Name, &Image, &BootBuffer);
      if (!EFI_ERROR (Status) && Recovery) {
        Image.Ramdisk = RecoveryImage.Ramdisk;
        Image.RamdiskSize = RecoveryImage.RamdiskSize;
        if (RecoveryImage.Cmdline[0] != 0) {
          CopyMem (Image.Cmdline, RecoveryImage.Cmdline, sizeof Image.Cmdline);
        }
      }
    }
  }

  if (EFI_ERROR (Status)) {
    goto Done;
  }
  if (Image.KernelSize == 0 || (Recovery && Image.RamdiskSize == 0)) {
    Status = EFI_UNSUPPORTED;
    goto Done;
  }

  UINTN KernelSize = DT_ADDRESS - KERNEL_BASE;
  BootLog (L"Loading ARM64 kernel (%u bytes in the image)", (UINT32)Image.KernelSize);
  Kernel = AllocatePool (KernelSize);
  if (Kernel == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Done;
  }
  BootLog (L"Decoding the ARM64 kernel");
  Status = ExpandKernel (Image.Kernel, Image.KernelSize, Kernel, &KernelSize);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  BootLog (L"Validating the decoded ARM64 kernel");
  if (KernelSize < 64 || CompareMem (Kernel + 56, "ARM\x64", 4) != 0) {
    Status = EFI_UNSUPPORTED;
    goto Done;
  }
  STATIC CONST CHAR8 MenuMarker[] = "DODGE-BOOT-MENU";
  for (UINTN Pos = 64; Pos + sizeof (MenuMarker) - 1 <= MIN (KernelSize, 512); ++Pos) {
    if (CompareMem (Kernel + Pos, MenuMarker, sizeof (MenuMarker) - 1) == 0) {
      Status = EFI_UNSUPPORTED;
      goto Done;
    }
  }

  UINT64 Offset = ReadUnaligned64 ((CONST UINT64 *)(Kernel + 8));
  UINT64 Footprint = ReadUnaligned64 ((CONST UINT64 *)(Kernel + 16));
  if (Offset >= DT_ADDRESS - KERNEL_BASE || Footprint == 0 ||
      MAX (Footprint, KernelSize) > DT_ADDRESS - KERNEL_BASE - Offset) {
    Status = EFI_BAD_BUFFER_SIZE;
    goto Done;
  }

  BootLog (L"Preparing the device tree and initramfs");
  Status = BuildHandoff (Recovery, &Image, BaseRamdisk, BaseSize, &Tree, &Ramdisk, &RamdiskSize);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  UINTN TreeSize = FdtTotalSize (Tree);
  UINT8 *Target = (UINT8 *)(UINTN)(KERNEL_BASE + Offset);
  VOID *TargetTree = (VOID *)(UINTN)DT_ADDRESS;
  VOID *TargetRamdisk = (VOID *)(UINTN)INITRD_ADDRESS;

  BootLog (L"Starting %s kernel (%u bytes)", Recovery ? L"recovery" : L"Android", (UINT32)KernelSize);
  BootLog (L"Signaling ReadyToBoot");
  EfiSignalEventReadyToBoot ();
  Status = ExitFirmware ();
  if (!EFI_ERROR (Status)) {
    // BootLog writes directly to the framebuffer without using boot services.
    BootLog (L"Copying kernel to 0x%lx", (UINT64)(UINTN)Target);
    CopyMem (Target, Kernel, KernelSize);
    BootLog (L"Copying the final device tree (%lu bytes)", (UINT64)TreeSize);
    CopyMem (TargetTree, Tree, TreeSize);
    BootLog (L"Copying the final initramfs (%lu bytes)", (UINT64)RamdiskSize);
    CopyMem (TargetRamdisk, Ramdisk, RamdiskSize);
    BootLog (L"Cleaning kernel and handoff data caches");
    WriteBackDataCacheRange (Target, KernelSize);
    WriteBackDataCacheRange (TargetTree, TreeSize);
    WriteBackDataCacheRange (TargetRamdisk, RamdiskSize);
    BootLog (L"Invalidating the kernel instruction cache");
    InvalidateInstructionCacheRange (Target, KernelSize);
    BootLog (L"Jumping to ARM64 kernel");
    EnterKernel ((UINTN)Target, DT_ADDRESS);
    CpuDeadLoop ();
  }

Done:
  BootLog (L"Boot failed: %r", Status);
  if (Ramdisk != NULL) {
    FreePool (Ramdisk);
  }
  if (Tree != NULL) {
    FreePool (Tree);
  }
  if (Kernel != NULL) {
    FreePool (Kernel);
  }
  if (VendorRamdisk != NULL) {
    FreePool (VendorRamdisk);
  }
  if (RecoveryBuffer != NULL) {
    FreePool (RecoveryBuffer);
  }
  if (BootBuffer != NULL) {
    FreePool (BootBuffer);
  }
  return Status;
}
