// SPDX-License-Identifier: BSD-2-Clause
#include "BootMenu.h"

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "puff.h"

#define LZ4_LEGACY_MAGIC 0x184C2102U
#define LZ4_BLOCK_MAX (8U * 1024U * 1024U)

STATIC BOOLEAN
Lz4Length (CONST UINT8 **Input, CONST UINT8 *End, UINTN *Length)
{
  if (*Length == 15) {
    UINT8 Value;
    do {
      if (*Input == End) {
        return FALSE;
      }
      Value = *(*Input)++;
      *Length += Value;
    } while (Value == 255);
  }
  return TRUE;
}

STATIC EFI_STATUS
Lz4Block (CONST UINT8 *Input, UINTN InputSize, UINT8 *Output, UINTN *OutputSize)
{
  CONST UINT8 *End = Input + InputSize;
  UINTN Used = 0;

  while (Input < End) {
    UINT8 Token = *Input++;
    UINTN Literal = Token >> 4;
    if (!Lz4Length (&Input, End, &Literal) ||
        Literal > (UINTN)(End - Input) || Literal > *OutputSize - Used) {
      return EFI_COMPROMISED_DATA;
    }
    CopyMem (Output + Used, Input, Literal);
    Input += Literal;
    Used += Literal;
    if (Input == End) {
      break;
    }
    if (End - Input < 2) {
      return EFI_COMPROMISED_DATA;
    }
    UINTN Offset = ReadUnaligned16 ((CONST UINT16 *)Input);
    Input += 2;
    UINTN Match = Token & 15;
    if (Offset == 0 || Offset > Used || !Lz4Length (&Input, End, &Match) ||
        Match + 4 > *OutputSize - Used) {
      return EFI_COMPROMISED_DATA;
    }
    Match += 4;
    while (Match-- != 0) {
      Output[Used] = Output[Used - Offset];
      ++Used;
    }
  }

  *OutputSize = Used;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ExpandLz4 (CONST UINT8 *Input, UINTN InputSize, UINT8 *Output, UINTN *OutputSize)
{
  UINTN Position = 4;
  UINTN Written = 0;
  while (InputSize - Position >= 4) {
    UINT32 Size = ReadUnaligned32 ((CONST UINT32 *)(Input + Position));
    // Some producers append a zero terminator or a DTB to the legacy stream.
    if (Size == 0 || Size == 0xEDFE0DD0U) {
      Position = InputSize;
      break;
    }
    Position += 4;
    if (Size > InputSize - Position || Size > LZ4_BLOCK_MAX + LZ4_BLOCK_MAX / 255 + 16) {
      return EFI_COMPROMISED_DATA;
    }
    UINTN Block = MIN (LZ4_BLOCK_MAX, *OutputSize - Written);
    EFI_STATUS Status = Lz4Block (Input + Position, Size, Output + Written, &Block);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Position += Size;
    Written += Block;
  }

  if (Position != InputSize || Written == 0) {
    return EFI_COMPROMISED_DATA;
  }
  *OutputSize = Written;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ExpandGzip (CONST UINT8 *Input, UINTN InputSize, UINT8 *Output, UINTN *OutputSize)
{
  if (InputSize < 18 || Input[2] != 8 || (Input[3] & 0xE0) != 0) {
    return EFI_COMPROMISED_DATA;
  }

  UINTN End = InputSize - 8;
  UINTN Position = 10;
  UINT8 Flags = Input[3];
  if ((Flags & 4) != 0) {
    if (End - Position < 2) {
      return EFI_COMPROMISED_DATA;
    }
    Position += 2 + ReadUnaligned16 ((CONST UINT16 *)(Input + Position));
    if (Position > End) {
      return EFI_COMPROMISED_DATA;
    }
  }
  for (UINT8 Flag = 8; Flag <= 16; Flag <<= 1) {
    if ((Flags & Flag) != 0) {
      while (Position < End && Input[Position] != 0) {
        ++Position;
      }
      if (Position == End) {
        return EFI_COMPROMISED_DATA;
      }
      ++Position;
    }
  }
  if ((Flags & 2) != 0) {
    Position += 2;
  }
  if (Position >= End) {
    return EFI_COMPROMISED_DATA;
  }

  unsigned long Written = (unsigned long)*OutputSize;
  unsigned long Consumed = (unsigned long)(End - Position);
  if (puff (Output, &Written, Input + Position, &Consumed) != 0) {
    return EFI_COMPROMISED_DATA;
  }
  CONST UINT8 *Trailer = Input + Position + Consumed;
  UINT32 Crc;
  EFI_STATUS Status = gBS->CalculateCrc32 (Output, Written, &Crc);
  if (EFI_ERROR (Status) || Crc != ReadUnaligned32 ((CONST UINT32 *)Trailer) ||
      Written != ReadUnaligned32 ((CONST UINT32 *)(Trailer + 4))) {
    return EFI_CRC_ERROR;
  }
  *OutputSize = Written;
  return EFI_SUCCESS;
}

EFI_STATUS
ExpandKernel (CONST UINT8 *Input, UINTN InputSize, UINT8 *Output, UINTN *OutputSize)
{
  if (InputSize >= 64 && CompareMem (Input + 56, "ARM\x64", 4) == 0) {
    if (InputSize > *OutputSize) {
      return EFI_BAD_BUFFER_SIZE;
    }
    CopyMem (Output, Input, InputSize);
    *OutputSize = InputSize;
    return EFI_SUCCESS;
  }
  if (InputSize >= 2 && Input[0] == 0x1F && Input[1] == 0x8B) {
    return ExpandGzip (Input, InputSize, Output, OutputSize);
  }
  if (InputSize >= 4 && ReadUnaligned32 ((CONST UINT32 *)Input) == LZ4_LEGACY_MAGIC) {
    return ExpandLz4 (Input, InputSize, Output, OutputSize);
  }
  return EFI_UNSUPPORTED;
}
