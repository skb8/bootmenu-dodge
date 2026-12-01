// SPDX-License-Identifier: BSD-2-Clause
#include "BootMenu.h"

#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleTextInEx.h>

#include "../../../../Silicon/Silicium/SiliciumPkg/Library/FrameBufferSerialPortLib/Font.h"

STATIC CONST UINT64 mFont[] = GLYPH_FONT;
STATIC UINT32 *mPixels;
STATIC UINTN mWidth, mHeight, mStride, mQuarter, mScale, mLine;
STATIC UINTN mLogY;
STATIC UINT32 mBlue, mAmber;
STATIC CHAR16 mNotice[256];

#define WHITE 0x00F3F4F6
#define GRAY  0x00B6BDC8
#define BLACK 0x00000000

STATIC VOID
Flush (UINTN First, UINTN End)
{
  WriteBackDataCacheRange (mPixels + First * mStride, (End - First) * mStride * sizeof (*mPixels));
}

STATIC VOID
Fill (UINTN Top, UINTN Height, UINT32 Color)
{
  for (UINTN Y = Top; Y < Top + Height; ++Y) {
    SetMem32 (mPixels + Y * mStride, mWidth * sizeof (*mPixels), Color);
  }
}

STATIC VOID
Text (UINTN X, UINTN Y, CONST CHAR16 *String, UINT32 Color, UINTN Scale)
{
  while (*String != 0 && X + FONT_WIDTH * Scale <= mWidth) {
    CHAR16 Character = *String++;
    UINT64 Glyph = mFont[(Character >= 32 && Character <= 126 ? Character : L'?') - 32];

    for (UINTN Row = 0; Row < 12; ++Row) {
      for (UINTN Column = 0; Column < FONT_WIDTH; ++Column) {
        if ((Glyph & (1ULL << ((Row % 6) * FONT_WIDTH + Column + (Row < 6 ? 32 : 0)))) == 0) {
          continue;
        }

        for (UINTN Dy = 0; Dy < Scale; ++Dy) {
          UINT32 *Pixel = mPixels + (Y + Row * Scale + Dy) * mStride + X + Column * Scale;
          for (UINTN Dx = 0; Dx < Scale; ++Dx) {
            Pixel[Dx] = Color;
          }
        }
      }
    }

    X += (FONT_WIDTH + 1) * Scale;
  }
}

EFI_STATUS
ScreenInit (VOID)
{
  EFI_HANDLE *Handles;
  UINTN Count;
  EFI_STATUS Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiGraphicsOutputProtocolGuid,
                                              NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *Mode = NULL;
  for (UINTN Index = 0; Index < Count; ++Index) {
    EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop)) &&
        Gop->Mode != NULL && Gop->Mode->Info != NULL && Gop->Mode->FrameBufferBase != 0 &&
        (Gop->Mode->Info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor ||
         Gop->Mode->Info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor)) {
      Mode = Gop->Mode;
      break;
    }
  }
  FreePool (Handles);
  if (Mode == NULL) {
    return EFI_UNSUPPORTED;
  }

  mWidth = Mode->Info->HorizontalResolution;
  mHeight = Mode->Info->VerticalResolution;
  mStride = Mode->Info->PixelsPerScanLine;
  if (mWidth < 320 || mHeight < 640 || mStride < mWidth ||
      (UINT64)mStride * mHeight > Mode->FrameBufferSize / sizeof (*mPixels)) {
    return EFI_UNSUPPORTED;
  }

  mPixels = (UINT32 *)(UINTN)Mode->FrameBufferBase;
  mQuarter = mHeight / 4;
  mLogY = mQuarter;
  mScale = MAX (1, MIN (mWidth / 320, mQuarter / 144));
  mLine = mScale * 18;
  BOOLEAN Rgb = Mode->Info->PixelFormat == PixelRedGreenBlueReserved8BitPerColor;
  mBlue = Rgb ? 0x00905017 : 0x00175090;
  mAmber = Rgb ? 0x006DCEFF : 0x00FFCE6D;
  return EFI_SUCCESS;
}

VOID
BootLog (CONST CHAR16 *Format, ...)
{
  CHAR16 Message[256];
  VA_LIST Args;
  VA_START (Args, Format);
  UINTN Length = UnicodeVSPrint (Message, sizeof Message, Format, Args);
  VA_END (Args);

  UINTN Scale = MAX (1, mScale - 1);
  UINTN Margin = mScale * 7;
  UINTN LineHeight = Scale * 18;
  UINTN Columns = (mWidth - 2 * Margin) / ((FONT_WIDTH + 1) * Scale);

  for (UINTN Start = 0; Start < Length;) {
    UINTN End = Start + MIN (Columns, Length - Start);
    CHAR16 Next = Message[End];
    Message[End] = 0;

    BOOLEAN Scrolled = mLogY + LineHeight > mHeight;
    if (Scrolled) {
      // Keep the screen contents moving together and clear only the newly exposed rows.
      UINTN RowBytes = mStride * sizeof (*mPixels);
      CopyMem (mPixels, mPixels + LineHeight * mStride, (mHeight - LineHeight) * RowBytes);
      Fill (mHeight - LineHeight, LineHeight, BLACK);
      mLogY -= LineHeight;
    }

    Text (Margin, mLogY + Scale * 2, Message + Start, WHITE, Scale);
    Flush (Scrolled ? 0 : mLogY, Scrolled ? mHeight : mLogY + LineHeight);
    mLogY += LineHeight;

    Message[End] = Next;
    Start = End;
  }
}

VOID
SetMenuStatus (CONST CHAR16 *Format, ...)
{
  VA_LIST Args;
  VA_START (Args, Format);
  UnicodeVSPrint (mNotice, sizeof mNotice, Format, Args);
  VA_END (Args);
}

typedef enum { KeyNone, KeyUp, KeyDown, KeySelect, KeyBack } MENU_KEY;

VOID
ShowProgress (CONST CHAR16 *Title, CONST CHAR16 *CONST *Rows, UINTN Count)
{
  UINTN Margin = mScale * 7;
  UINTN Visible = (mQuarter - Margin) / mLine - 1;
  Fill (0, mQuarter, BLACK);
  Text (Margin, Margin, Title, mAmber, mScale);
  for (UINTN Row = 0; Row < MIN (Count, Visible); ++Row) {
    Text (Margin, Margin + (Row + 1) * mLine, Rows[Row], WHITE, mScale);
  }
  Flush (0, mQuarter);
}

STATIC MENU_KEY
ReadKey (VOID)
{
  UINTN Count;
  EFI_HANDLE *Handles;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleTextInProtocolGuid,
                                        NULL, &Count, &Handles))) {
    return KeyNone;
  }

  MENU_KEY Result = KeyNone;
  for (UINTN Index = 0; Index < Count && Result == KeyNone; ++Index) {
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL *Input;
    EFI_INPUT_KEY Key;
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiSimpleTextInProtocolGuid, (VOID **)&Input)) ||
        EFI_ERROR (Input->ReadKeyStroke (Input, &Key))) {
      continue;
    }
    if (Key.ScanCode == SCAN_UP) {
      Result = KeyUp;
    } else if (Key.ScanCode == SCAN_DOWN) {
      Result = KeyDown;
    } else if (Key.UnicodeChar == CHAR_CARRIAGE_RETURN || Key.ScanCode == SCAN_SUSPEND) {
      Result = KeySelect;
    } else if (Key.ScanCode == SCAN_ESC || Key.UnicodeChar == CHAR_BACKSPACE) {
      Result = KeyBack;
    }
  }
  FreePool (Handles);
  return Result;
}

STATIC UINTN
ChooseMenu (CONST CHAR16 *Title, UINTN Count, MENU_LABEL Label, VOID *Context,
            UINTN Selected, UINT32 TimeoutSeconds)
{
  UINTN Margin = mScale * 7;
  UINTN Visible = (mQuarter - Margin) / mLine - 4;
  UINTN First = 0;
  EFI_EVENT Timer = NULL;
  Selected = MIN (Selected, Count - 1);
  if (TimeoutSeconds != 0) {
    EFI_STATUS Status = gBS->CreateEvent (EVT_TIMER, TPL_APPLICATION, NULL, NULL, &Timer);
    if (EFI_ERROR (Status)) {
      Timer = NULL;
    } else if (EFI_ERROR (gBS->SetTimer (Timer, TimerRelative, (UINT64)TimeoutSeconds * 10000000ULL))) {
      gBS->CloseEvent (Timer);
      Timer = NULL;
    }
  }

  for (;;) {
    if (Selected < First) {
      First = Selected;
    } else if (Selected - First >= Visible) {
      First = Selected - Visible + 1;
    }

    Fill (0, mQuarter, BLACK);
    Text (Margin, Margin, Title, mAmber, mScale);
    Text (Margin, Margin + mLine, L"Volume: move   Power: select", GRAY, mScale);
    for (UINTN Row = 0; Row < Visible && First + Row < Count; ++Row) {
      UINTN Y = Margin + (Row + 2) * mLine;
      if (First + Row == Selected) {
        Fill (Y - mScale, mLine, mBlue);
      }
      Text (Margin, Y, Label (Context, First + Row), WHITE, mScale);
    }
    if (Count > Visible) {
      CHAR16 Position[32];
      UnicodeSPrint (Position, sizeof Position, L"%u / %u", (UINT32)(Selected + 1), (UINT32)Count);
      Text (Margin, Margin + (Visible + 2) * mLine, Position, GRAY, MAX (1, mScale - 1));
    }
    if (mNotice[0] != 0) {
      Text (Margin, mQuarter - mLine, mNotice, mAmber, MAX (1, mScale - 1));
    } else if (Timer != NULL) {
      CHAR16 Hint[64];
      UnicodeSPrint (Hint, sizeof Hint, L"Auto-boot after %u seconds", TimeoutSeconds);
      Text (Margin, mQuarter - mLine, Hint, GRAY, MAX (1, mScale - 1));
    }
    Flush (0, mQuarter);

    MENU_KEY Key;
    do {
      gBS->Stall (20000);
      Key = ReadKey ();
      if (Key == KeyNone && Timer != NULL && gBS->CheckEvent (Timer) == EFI_SUCCESS) {
        gBS->CloseEvent (Timer);
        return Selected;
      }
    } while (Key == KeyNone);

    if (Timer != NULL) {
      gBS->CloseEvent (Timer);
      Timer = NULL;
    }
    mNotice[0] = 0;
    if (Key == KeySelect || Key == KeyBack) {
      return Key == KeySelect ? Selected : MAX_UINTN;
    }
    if (Key == KeyUp) {
      Selected = Selected == 0 ? Count - 1 : Selected - 1;
    } else {
      Selected = (Selected + 1) % Count;
    }
  }
}

UINTN
MenuChoose (CONST CHAR16 *Title, UINTN Count, MENU_LABEL Label, VOID *Context, UINTN Selected)
{
  return ChooseMenu (Title, Count, Label, Context, Selected, 0);
}

STATIC CONST CHAR16 *
ListLabel (VOID *Context, UINTN Index)
{
  return ((CONST CHAR16 *CONST *)Context)[Index];
}

UINTN
ChooseList (CONST CHAR16 *Title, CONST CHAR16 *CONST *Labels, UINTN Count, UINTN Selected)
{
  return ChooseListWithTimeout (Title, Labels, Count, Selected, 0);
}

UINTN
ChooseListWithTimeout (CONST CHAR16 *Title, CONST CHAR16 *CONST *Labels, UINTN Count,
                       UINTN Selected, UINT32 TimeoutSeconds)
{
  return ChooseMenu (Title, Count, ListLabel, (VOID *)Labels, Selected, TimeoutSeconds);
}
