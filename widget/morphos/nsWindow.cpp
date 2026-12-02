/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsWindow.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfxContext.h"
#include "gfxUtils.h"
#include "mozilla/MouseEvents.h"
#include "mozilla/MiscEvents.h"
#include "mozilla/LookAndFeel.h"
#include "mozilla/Preferences.h"
#include "mozilla/TextEventDispatcher.h"
#include "mozilla/TextEventDispatcherListener.h"
#include "mozilla/TextEvents.h"
#include "mozilla/gfx/2D.h"
#include "Layers.h"
#include "MorphOSMUI.h"
#include "nsAppShell.h"
#include "nsDragServiceMorphOS.h"
#include "nsGkAtoms.h"
#include "nsIDragService.h"
#include "nsNativeMenuMorphOS.h"
#include "nsScreenManagerMorphOS.h"
#include "nsComponentManagerUtils.h"
#include "nsServiceManagerUtils.h"
#include "mozilla/Unused.h"
#include "nsDebug.h"
#include "nsMathUtils.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsNativeCharsetUtils.h"
#include "nsReadableUtils.h"

// The SDK headers come last: exec/types.h defines NULL/TRUE/FALSE, and with
// -D_NO_PPCINLINE the clib prototypes are the ones we call.
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/keymap.h>
#pragma GCC visibility push(default)
#include <proto/cgxvideo.h>
#pragma GCC visibility pop
#include <proto/cybergraphics.h>
#include <proto/icon.h>
#include <proto/wb.h>
#include <devices/inputevent.h>
#include <devices/rawkeycodes.h>
#include <intuition/extensions.h>
#include <intuition/intuition.h>
#include <intuition/pointerclass.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <cybergraphx/cgxvideo.h>
#include <cybergraphx/cybergraphics.h>
#include <workbench/workbench.h>
#include <utility/tagitem.h>

// The video overlay consumes decoder planes directly, so the frame layout comes
// from the layers image, not from a copy.
#include "ImageContainer.h"
#include "ImageLayers.h"

// Paint-wall attribution: private diagnostic, see
// dev/notes/paintwall-2026-11-06 and reviews-20261031/COMPOSITOR-BIG-NUMBERS.md.
// Inert (no clock reads, no counters, no trace output) unless
// MOZ_MORPHOS_PAINT_WALL is set.
#include "paint-wall-helper.h"

using namespace mozilla;
using namespace mozilla::gfx;
using namespace mozilla::widget;

namespace {

/* TextEventDispatcher::BeginNativeInputTransaction() refuses to start
 * without a native listener.  There is no IME on MorphOS, so every
 * notification is a no-op; the keymap has already filled in the character
 * data by the time WillDispatchKeyboardEvent() would be called. */
class MorphOSKeyListener final : public TextEventDispatcherListener
{
public:
  NS_DECL_ISUPPORTS

  NS_IMETHOD NotifyIME(TextEventDispatcher* aTextEventDispatcher,
                       const IMENotification& aNotification) override
  {
    return NS_OK;
  }

  NS_IMETHOD_(void) OnRemovedFrom(
    TextEventDispatcher* aTextEventDispatcher) override
  {
  }

  NS_IMETHOD_(void) WillDispatchKeyboardEvent(
    TextEventDispatcher* aTextEventDispatcher,
    WidgetKeyboardEvent& aKeyboardEvent,
    uint32_t aIndexOfKeypress,
    void* aData) override
  {
  }

private:
  ~MorphOSKeyListener()
  {
  }
};

NS_IMPL_ISUPPORTS(MorphOSKeyListener, TextEventDispatcherListener,
                  nsISupportsWeakReference)

} // namespace

// Windows with a native Intuition window, in creation order.  Only touched
// from the main thread: Create/Destroy and the IDCMP drain in the app shell.
static nsWindow* sWindowList = nullptr;
static bool sScreenSuspended = false;

// VANILLAKEY is deliberately absent: when it is set together with RAWKEY,
// Intuition delivers printable keys as VANILLAKEY and never reports their
// upstrokes, which leaves Gecko without keydown/keyup pairs.
static const ULONG kIDCMPFlags =
  IDCMP_REFRESHWINDOW | IDCMP_NEWSIZE | IDCMP_MOUSEBUTTONS | IDCMP_MOUSEMOVE |
  IDCMP_RAWKEY | IDCMP_INTUITICKS | IDCMP_GADGETUP |
  IDCMP_ACTIVEWINDOW | IDCMP_INACTIVEWINDOW | IDCMP_CHANGEWINDOW |
  IDCMP_CLOSEWINDOW;

static ULONG
NativePointerTypeForCursor(nsCursor aCursor)
{
  switch (aCursor) {
    case eCursor_standard:
      return POINTERTYPE_NORMAL;
    case eCursor_hyperlink:
      return POINTERTYPE_SELECTLINK;
    case eCursor_select:
    case eCursor_vertical_text:
      return POINTERTYPE_SELECTTEXT;
    case eCursor_spinning:
      return POINTERTYPE_WORKING;
    case eCursor_wait:
      return POINTERTYPE_BUSY;
    case eCursor_crosshair:
    case eCursor_cell:
      return POINTERTYPE_AIMING;
    case eCursor_move:
    case eCursor_grab:
    case eCursor_grabbing:
    case eCursor_all_scroll:
      return POINTERTYPE_MOVE;
    case eCursor_e_resize:
    case eCursor_w_resize:
    case eCursor_ew_resize:
    case eCursor_col_resize:
      return POINTERTYPE_HORIZONTALRESIZE;
    case eCursor_n_resize:
    case eCursor_s_resize:
    case eCursor_ns_resize:
    case eCursor_row_resize:
      return POINTERTYPE_VERTICALRESIZE;
    case eCursor_ne_resize:
    case eCursor_sw_resize:
    case eCursor_nesw_resize:
      return POINTERTYPE_DIAGONALRESIZE1;
    case eCursor_nw_resize:
    case eCursor_se_resize:
    case eCursor_nwse_resize:
      return POINTERTYPE_DIAGONALRESIZE2;
    case eCursor_not_allowed:
    case eCursor_no_drop:
      return POINTERTYPE_NOTAVAILABLE;
    case eCursor_context_menu:
    case eCursor_alias:
    case eCursor_copy:
    case eCursor_zoom_in:
    case eCursor_zoom_out:
      return POINTERTYPE_ALTERNATIVECHOICE;
    case eCursor_help:
      return POINTERTYPE_HELP;
    case eCursor_none:
      return POINTERTYPE_INVISIBLE;
    default:
      return POINTERTYPE_NORMAL;
  }
}

static int32_t
NativeSizeLimit(int32_t aOuterSize)
{
  return int32_t(std::min<int64_t>(32767,
    std::max<int64_t>(1, aOuterSize)));
}

static ULONG
NativeFlagsForBorderStyle(nsBorderStyle aStyle, nsWindowType aType)
{
  if (aType == eWindowType_popup) {
    /* XUL menus, panels and tooltips are positioned by Gecko with the
     * popup's *client* area at the screen rectangle it computed (nsView::
     * CalcWidgetBounds adds the parent's origin, nsMenuPopupFrame::
     * SetPopupPosition only accounts for a client offset on panels).  A
     * native border/title bar would therefore shift the menu content down
     * by the border height and paint the (empty) title bar over the menu
     * label above it.  Intuition also must not activate popups: the
     * browser window has to keep keyboard focus while a menu is open. */
    return WFLG_BORDERLESS | WFLG_REPORTMOUSE | WFLG_RMBTRAP;
  }

  ULONG flags = WFLG_ACTIVATE | WFLG_REPORTMOUSE | WFLG_RMBTRAP;
  if (aType == eWindowType_toplevel || aType == eWindowType_dialog) {
    flags |= WFLG_SIMPLE_REFRESH;
  }
  if (aStyle == eBorderStyle_default || aStyle == eBorderStyle_all) {
    return flags | WFLG_DRAGBAR | WFLG_DEPTHGADGET | WFLG_CLOSEGADGET |
           WFLG_SIZEGADGET | WFLG_SIZEBRIGHT | WFLG_SIZEBBOTTOM;
  }

  if (aStyle & eBorderStyle_title) {
    flags |= WFLG_DRAGBAR;
  }
  if (aStyle & eBorderStyle_close) {
    flags |= WFLG_CLOSEGADGET;
  }
  if (aStyle & eBorderStyle_resizeh) {
    flags |= WFLG_SIZEGADGET | WFLG_SIZEBRIGHT | WFLG_SIZEBBOTTOM;
  }
  if ((aStyle & eBorderStyle_border) || (aStyle & eBorderStyle_resizeh)) {
    flags |= WFLG_DEPTHGADGET;
  }
  return flags;
}

// Real height of the screen titlebar for the current skin.  GetSkinInfoAttr
// is the authoritative source; a hidden or disappearing titlebar reports 0,
// in which case BarHeight + 1 (the compat form of the same value) is the
// fallback that never under-reports a visible bar.
static int32_t
ScreenTitlebarHeight(struct Screen* aScreen)
{
  int32_t height = 0;

  struct DrawInfo* drawInfo = GetScreenDrawInfo(aScreen);
  if (drawInfo) {
    height = static_cast<int32_t>(
      GetSkinInfoAttr(drawInfo, SI_ScreenTitlebarHeight, TAG_DONE));
    FreeScreenDrawInfo(aScreen, drawInfo);
  }

  if (height <= 0) {
    height = aScreen->BarHeight + 1;
  }
  return height;
}

static Modifiers
ModifiersForQualifier(uint16_t aQualifier)
{
  Modifiers modifiers = 0;
  if (aQualifier & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT)) {
    modifiers |= MODIFIER_SHIFT;
  }
  if (aQualifier & IEQUALIFIER_CONTROL) {
    modifiers |= MODIFIER_CONTROL;
  }
  if (aQualifier & IEQUALIFIER_LALT) {
    modifiers |= MODIFIER_ALT;
  }
  if (aQualifier & IEQUALIFIER_RALT) {
    /* MorphOS uses the right Alt key as AltGr: the keymap produces the
     * alternate character and the editor must still insert it, so this must
     * not be MODIFIER_ALT (TextEventDispatcher::IsInputtingText() rejects
     * that). */
    modifiers |= MODIFIER_ALTGRAPH;
  }
  /* Map both Amiga/Command keys to Meta (ui.key.accelKey = 224): Intuition
   * COMMSEQ only matches RCOMMAND, while PowerBook/iBook keyboards only have
   * a Left Command key (IEQUALIFIER_LCOMMAND); matches Odyssey/Wayfarer. */
  if (aQualifier & (IEQUALIFIER_LCOMMAND | IEQUALIFIER_RCOMMAND)) {
    modifiers |= MODIFIER_META;
  }
  return modifiers;
}

static int16_t
ButtonMaskForQualifier(uint16_t aQualifier)
{
  int16_t buttons = 0;
  if (aQualifier & IEQUALIFIER_LEFTBUTTON) {
    buttons |= WidgetMouseEvent::eLeftButtonFlag;
  }
  if (aQualifier & IEQUALIFIER_RBUTTON) {
    buttons |= WidgetMouseEvent::eRightButtonFlag;
  }
  if (aQualifier & IEQUALIFIER_MIDBUTTON) {
    buttons |= WidgetMouseEvent::eMiddleButtonFlag;
  }
  return buttons;
}

namespace {

struct KeyInfo
{
  KeyInfo()
    : mKeyCode(0)
    , mKeyNameIndex(KEY_NAME_INDEX_Unidentified)
  {
  }

  uint32_t mKeyCode;
  KeyNameIndex mKeyNameIndex;
};

struct MappedText
{
  MappedText()
    : mLength(0)
    , mCharCode(0)
  {
    mText[0] = mText[1] = 0;
  }

  char16_t mText[2];
  uint32_t mLength;
  uint32_t mCharCode;
};

bool
IsNativeEditShortcut(const WidgetKeyboardEvent& aEvent)
{
  if (!(aEvent.mModifiers & (MODIFIER_CONTROL | MODIFIER_META)) ||
      (aEvent.mModifiers & (MODIFIER_ALT | MODIFIER_OS)) ||
      aEvent.mKeyValue.Length() != 1) {
    return false;
  }

  char16_t ch = aEvent.mKeyValue[0];
  if (ch >= 'A' && ch <= 'Z') {
    ch += 'a' - 'A';
  }
  if (aEvent.mModifiers & MODIFIER_SHIFT) {
    return ch == 'z';
  }
  switch (ch) {
    case 'a':
    case 'c':
    case 'v':
    case 'x':
    case 'y':
    case 'z':
      return true;
    default:
      return false;
  }
}

uint32_t
VirtualKeyForChar(uint32_t aChar)
{
  if (aChar >= 'a' && aChar <= 'z') {
    return nsIDOMKeyEvent::DOM_VK_A + (aChar - 'a');
  }
  if (aChar >= 'A' && aChar <= 'Z') {
    return nsIDOMKeyEvent::DOM_VK_A + (aChar - 'A');
  }
  if (aChar >= '0' && aChar <= '9') {
    return nsIDOMKeyEvent::DOM_VK_0 + (aChar - '0');
  }

  switch (aChar) {
    case ';': case ':': return nsIDOMKeyEvent::DOM_VK_SEMICOLON;
    case '=': case '+': return nsIDOMKeyEvent::DOM_VK_EQUALS;
    case ',': case '<': return nsIDOMKeyEvent::DOM_VK_COMMA;
    case '-': case '_': return nsIDOMKeyEvent::DOM_VK_HYPHEN_MINUS;
    case '.': case '>': return nsIDOMKeyEvent::DOM_VK_PERIOD;
    case '/': case '?': return nsIDOMKeyEvent::DOM_VK_SLASH;
    case '`': case '~': return nsIDOMKeyEvent::DOM_VK_BACK_QUOTE;
    case '[': case '{': return nsIDOMKeyEvent::DOM_VK_OPEN_BRACKET;
    case '\\': case '|': return nsIDOMKeyEvent::DOM_VK_BACK_SLASH;
    case ' ': return nsIDOMKeyEvent::DOM_VK_SPACE;
    case ']': case '}': return nsIDOMKeyEvent::DOM_VK_CLOSE_BRACKET;
    case '\'': case '"': return nsIDOMKeyEvent::DOM_VK_QUOTE;
  }
  return 0;
}

bool
SpecialKeyInfo(uint16_t aCode, KeyInfo& aInfo)
{
  struct Entry
  {
    uint16_t mRawKey;
    uint32_t mKeyCode;
    KeyNameIndex mKeyNameIndex;
  };

  static const Entry entries[] = {
    { RAWKEY_BACKSPACE, nsIDOMKeyEvent::DOM_VK_BACK_SPACE,
      KEY_NAME_INDEX_Backspace },
    { RAWKEY_TAB, nsIDOMKeyEvent::DOM_VK_TAB, KEY_NAME_INDEX_Tab },
    { RAWKEY_RETURN, nsIDOMKeyEvent::DOM_VK_RETURN, KEY_NAME_INDEX_Enter },
    { RAWKEY_KP_ENTER, nsIDOMKeyEvent::DOM_VK_RETURN, KEY_NAME_INDEX_Enter },
    { RAWKEY_ESCAPE, nsIDOMKeyEvent::DOM_VK_ESCAPE, KEY_NAME_INDEX_Escape },
    { RAWKEY_DELETE, nsIDOMKeyEvent::DOM_VK_DELETE, KEY_NAME_INDEX_Delete },
    { RAWKEY_INSERT, nsIDOMKeyEvent::DOM_VK_INSERT, KEY_NAME_INDEX_Insert },
    { RAWKEY_PAGEUP, nsIDOMKeyEvent::DOM_VK_PAGE_UP,
      KEY_NAME_INDEX_PageUp },
    { RAWKEY_PAGEDOWN, nsIDOMKeyEvent::DOM_VK_PAGE_DOWN,
      KEY_NAME_INDEX_PageDown },
    { RAWKEY_HOME, nsIDOMKeyEvent::DOM_VK_HOME, KEY_NAME_INDEX_Home },
    { RAWKEY_END, nsIDOMKeyEvent::DOM_VK_END, KEY_NAME_INDEX_End },
    { RAWKEY_UP, nsIDOMKeyEvent::DOM_VK_UP, KEY_NAME_INDEX_ArrowUp },
    { RAWKEY_DOWN, nsIDOMKeyEvent::DOM_VK_DOWN, KEY_NAME_INDEX_ArrowDown },
    { RAWKEY_LEFT, nsIDOMKeyEvent::DOM_VK_LEFT, KEY_NAME_INDEX_ArrowLeft },
    { RAWKEY_RIGHT, nsIDOMKeyEvent::DOM_VK_RIGHT, KEY_NAME_INDEX_ArrowRight },
    { RAWKEY_HELP, nsIDOMKeyEvent::DOM_VK_HELP, KEY_NAME_INDEX_Help },
    { RAWKEY_PAUSE, nsIDOMKeyEvent::DOM_VK_PAUSE, KEY_NAME_INDEX_Pause },
    { RAWKEY_PRTSCREEN, nsIDOMKeyEvent::DOM_VK_PRINTSCREEN,
      KEY_NAME_INDEX_PrintScreen },
    { RAWKEY_SCRLOCK, nsIDOMKeyEvent::DOM_VK_SCROLL_LOCK,
      KEY_NAME_INDEX_ScrollLock },
    { RAWKEY_NUMLOCK, nsIDOMKeyEvent::DOM_VK_NUM_LOCK,
      KEY_NAME_INDEX_NumLock },
    { RAWKEY_CAPSLOCK, nsIDOMKeyEvent::DOM_VK_CAPS_LOCK,
      KEY_NAME_INDEX_CapsLock },
    { RAWKEY_LSHIFT, nsIDOMKeyEvent::DOM_VK_SHIFT, KEY_NAME_INDEX_Shift },
    { RAWKEY_RSHIFT, nsIDOMKeyEvent::DOM_VK_SHIFT, KEY_NAME_INDEX_Shift },
    { RAWKEY_CONTROL, nsIDOMKeyEvent::DOM_VK_CONTROL, KEY_NAME_INDEX_Control },
    { RAWKEY_LALT, nsIDOMKeyEvent::DOM_VK_ALT, KEY_NAME_INDEX_Alt },
    { RAWKEY_RALT, nsIDOMKeyEvent::DOM_VK_ALT, KEY_NAME_INDEX_Alt },
    { RAWKEY_LAMIGA, nsIDOMKeyEvent::DOM_VK_META, KEY_NAME_INDEX_Meta },
    { RAWKEY_RAMIGA, nsIDOMKeyEvent::DOM_VK_META, KEY_NAME_INDEX_Meta },
    { RAWKEY_F1, nsIDOMKeyEvent::DOM_VK_F1, KEY_NAME_INDEX_F1 },
    { RAWKEY_F2, nsIDOMKeyEvent::DOM_VK_F2, KEY_NAME_INDEX_F2 },
    { RAWKEY_F3, nsIDOMKeyEvent::DOM_VK_F3, KEY_NAME_INDEX_F3 },
    { RAWKEY_F4, nsIDOMKeyEvent::DOM_VK_F4, KEY_NAME_INDEX_F4 },
    { RAWKEY_F5, nsIDOMKeyEvent::DOM_VK_F5, KEY_NAME_INDEX_F5 },
    { RAWKEY_F6, nsIDOMKeyEvent::DOM_VK_F6, KEY_NAME_INDEX_F6 },
    { RAWKEY_F7, nsIDOMKeyEvent::DOM_VK_F7, KEY_NAME_INDEX_F7 },
    { RAWKEY_F8, nsIDOMKeyEvent::DOM_VK_F8, KEY_NAME_INDEX_F8 },
    { RAWKEY_F9, nsIDOMKeyEvent::DOM_VK_F9, KEY_NAME_INDEX_F9 },
    { RAWKEY_F10, nsIDOMKeyEvent::DOM_VK_F10, KEY_NAME_INDEX_F10 },
    { RAWKEY_F11, nsIDOMKeyEvent::DOM_VK_F11, KEY_NAME_INDEX_F11 },
    { RAWKEY_F12, nsIDOMKeyEvent::DOM_VK_F12, KEY_NAME_INDEX_F12 }
  };

  for (const Entry& entry : entries) {
    if (entry.mRawKey == aCode) {
      aInfo.mKeyCode = entry.mKeyCode;
      aInfo.mKeyNameIndex = entry.mKeyNameIndex;
      return true;
    }
  }
  return false;
}

/* KeyboardEvent.code.  Rawkeys are key positions named after the US layout
 * (devices/rawkeycodes.h), the same convention as the DOM code values, so
 * this is a fixed position table with no keymap in it: RAWKEY_Z is "KeyZ"
 * even where the German keymap prints Y on it.  Without it every key had
 * code "" and pages that bind shortcuts by code (YouTube's player: Space,
 * K, J, L, M, F, C, the arrows) ignored the keyboard. */
CodeNameIndex
CodeNameIndexForRawKey(uint16_t aCode)
{
  if (aCode >= 128) {
    return CODE_NAME_INDEX_UNKNOWN;
  }
  static const struct RawKeyTable {
    CodeNameIndex map[128];
    RawKeyTable() {
      for (auto& entry : map) {
        entry = CODE_NAME_INDEX_UNKNOWN;
      }
      static_assert(CODE_NAME_INDEX_KeyZ - CODE_NAME_INDEX_KeyA == 25 &&
                    CODE_NAME_INDEX_Digit9 - CODE_NAME_INDEX_Digit1 == 8 &&
                    CODE_NAME_INDEX_F10 - CODE_NAME_INDEX_F1 == 9,
                    "code name list is no longer contiguous");
      static const struct {
        uint16_t mFirst;
        const char* mLetters;
      } rows[] = {
        { RAWKEY_Q, "QWERTYUIOP" },
        { RAWKEY_A, "ASDFGHJKL" },
        { RAWKEY_Z, "ZXCVBNM" }
      };
      for (const auto& row : rows) {
        for (size_t i = 0; row.mLetters[i]; ++i) {
          map[row.mFirst + i] = CodeNameIndex(CODE_NAME_INDEX_KeyA +
                                              (row.mLetters[i] - 'A'));
        }
      }
      for (uint16_t k = RAWKEY_1; k <= RAWKEY_9; ++k) {
        map[k] = CodeNameIndex(CODE_NAME_INDEX_Digit1 + (k - RAWKEY_1));
      }
      for (uint16_t k = RAWKEY_F1; k <= RAWKEY_F10; ++k) {
        map[k] = CodeNameIndex(CODE_NAME_INDEX_F1 + (k - RAWKEY_F1));
      }
      map[RAWKEY_TILDE] = CODE_NAME_INDEX_Backquote;
      map[RAWKEY_0] = CODE_NAME_INDEX_Digit0;
      map[RAWKEY_MINUS] = CODE_NAME_INDEX_Minus;
      map[RAWKEY_EQUAL] = CODE_NAME_INDEX_Equal;
      map[RAWKEY_BACKSLASH] = CODE_NAME_INDEX_Backslash;
      map[RAWKEY_LBRACKET] = CODE_NAME_INDEX_BracketLeft;
      map[RAWKEY_RBRACKET] = CODE_NAME_INDEX_BracketRight;
      map[RAWKEY_SEMICOLON] = CODE_NAME_INDEX_Semicolon;
      map[RAWKEY_QUOTE] = CODE_NAME_INDEX_Quote;
      // The ISO key left of Return ('#'): UI Events gives it the US '\' code.
      map[RAWKEY_2B] = CODE_NAME_INDEX_Backslash;
      map[RAWKEY_LESSGREATER] = CODE_NAME_INDEX_IntlBackslash;
      map[RAWKEY_COMMA] = CODE_NAME_INDEX_Comma;
      map[RAWKEY_PERIOD] = CODE_NAME_INDEX_Period;
      map[RAWKEY_SLASH] = CODE_NAME_INDEX_Slash;
      map[RAWKEY_SPACE] = CODE_NAME_INDEX_Space;
      map[RAWKEY_BACKSPACE] = CODE_NAME_INDEX_Backspace;
      map[RAWKEY_TAB] = CODE_NAME_INDEX_Tab;
      map[RAWKEY_RETURN] = CODE_NAME_INDEX_Enter;
      map[RAWKEY_ESCAPE] = CODE_NAME_INDEX_Escape;
      map[RAWKEY_DELETE] = CODE_NAME_INDEX_Delete;
      map[RAWKEY_INSERT] = CODE_NAME_INDEX_Insert;
      map[RAWKEY_PAGEUP] = CODE_NAME_INDEX_PageUp;
      map[RAWKEY_PAGEDOWN] = CODE_NAME_INDEX_PageDown;
      map[RAWKEY_HOME] = CODE_NAME_INDEX_Home;
      map[RAWKEY_END] = CODE_NAME_INDEX_End;
      map[RAWKEY_UP] = CODE_NAME_INDEX_ArrowUp;
      map[RAWKEY_DOWN] = CODE_NAME_INDEX_ArrowDown;
      map[RAWKEY_LEFT] = CODE_NAME_INDEX_ArrowLeft;
      map[RAWKEY_RIGHT] = CODE_NAME_INDEX_ArrowRight;
      map[RAWKEY_F11] = CODE_NAME_INDEX_F11;
      map[RAWKEY_F12] = CODE_NAME_INDEX_F12;
      map[RAWKEY_HELP] = CODE_NAME_INDEX_Help;
      map[RAWKEY_PRTSCREEN] = CODE_NAME_INDEX_PrintScreen;
      map[RAWKEY_SCRLOCK] = CODE_NAME_INDEX_ScrollLock;
      map[RAWKEY_PAUSE] = CODE_NAME_INDEX_Pause;
      map[RAWKEY_NUMLOCK] = CODE_NAME_INDEX_NumLock;
      map[RAWKEY_KP_0] = CODE_NAME_INDEX_Numpad0;
      map[RAWKEY_KP_1] = CODE_NAME_INDEX_Numpad1;
      map[RAWKEY_KP_2] = CODE_NAME_INDEX_Numpad2;
      map[RAWKEY_KP_3] = CODE_NAME_INDEX_Numpad3;
      map[RAWKEY_KP_4] = CODE_NAME_INDEX_Numpad4;
      map[RAWKEY_KP_5] = CODE_NAME_INDEX_Numpad5;
      map[RAWKEY_KP_6] = CODE_NAME_INDEX_Numpad6;
      map[RAWKEY_KP_7] = CODE_NAME_INDEX_Numpad7;
      map[RAWKEY_KP_8] = CODE_NAME_INDEX_Numpad8;
      map[RAWKEY_KP_9] = CODE_NAME_INDEX_Numpad9;
      map[RAWKEY_KP_DECIMAL] = CODE_NAME_INDEX_NumpadDecimal;
      map[RAWKEY_KP_ENTER] = CODE_NAME_INDEX_NumpadEnter;
      map[RAWKEY_KP_MINUS] = CODE_NAME_INDEX_NumpadSubtract;
      map[RAWKEY_KP_PLUS] = CODE_NAME_INDEX_NumpadAdd;
      map[RAWKEY_KP_MULTIPLY] = CODE_NAME_INDEX_NumpadMultiply;
      map[RAWKEY_KP_DIVIDE] = CODE_NAME_INDEX_NumpadDivide;
      // Amiga keypad parentheses (no header names: 0x5A, 0x5B).
      map[0x5A] = CODE_NAME_INDEX_NumpadParenLeft;
      map[0x5B] = CODE_NAME_INDEX_NumpadParenRight;
      map[RAWKEY_LSHIFT] = CODE_NAME_INDEX_ShiftLeft;
      map[RAWKEY_RSHIFT] = CODE_NAME_INDEX_ShiftRight;
      map[RAWKEY_CAPSLOCK] = CODE_NAME_INDEX_CapsLock;
      // One rawkey for both Control keys.
      map[RAWKEY_CONTROL] = CODE_NAME_INDEX_ControlLeft;
      map[RAWKEY_LALT] = CODE_NAME_INDEX_AltLeft;
      map[RAWKEY_RALT] = CODE_NAME_INDEX_AltRight;
      // This engine's name for MetaLeft/MetaRight (Firefox renamed them in 118).
      map[RAWKEY_LAMIGA] = CODE_NAME_INDEX_OSLeft;
      map[RAWKEY_RAMIGA] = CODE_NAME_INDEX_OSRight;
      // CDTV/multimedia keys; rewind and fast forward (MEDIA5/6) have no code.
      map[RAWKEY_MEDIA1] = CODE_NAME_INDEX_MediaStop;
      map[RAWKEY_MEDIA2] = CODE_NAME_INDEX_MediaPlayPause;
      map[RAWKEY_MEDIA3] = CODE_NAME_INDEX_MediaTrackPrevious;
      map[RAWKEY_MEDIA4] = CODE_NAME_INDEX_MediaTrackNext;
    }
  } kRawKeyToCode;
  return kRawKeyToCode.map[aCode];
}

bool
IsModifierRawKey(uint16_t aCode)
{
  switch (aCode) {
    case RAWKEY_LSHIFT:
    case RAWKEY_RSHIFT:
    case RAWKEY_CAPSLOCK:
    case RAWKEY_CONTROL:
    case RAWKEY_LALT:
    case RAWKEY_RALT:
    case RAWKEY_LAMIGA:
    case RAWKEY_RAMIGA:
    case RAWKEY_NUMLOCK:
    case RAWKEY_SCRLOCK:
      return true;
    default:
      return false;
  }
}

void
AppendUCS4(uint32_t aChar, MappedText& aText)
{
  if (aChar <= 0xFFFF) {
    aText.mText[0] = static_cast<char16_t>(aChar);
    aText.mLength = 1;
  } else {
    uint32_t value = aChar - 0x10000;
    aText.mText[0] = static_cast<char16_t>(0xD800 + (value >> 10));
    aText.mText[1] = static_cast<char16_t>(0xDC00 + (value & 0x3FF));
    aText.mLength = 2;
  }
  /* TextEventDispatcher derives the keypress charCode from the first UTF-16
   * code unit; for a surrogate pair that is the high surrogate, as on gtk. */
  aText.mCharCode = aText.mText[0];
}

/* Map one raw key to Unicode.  keymap.library's MapRawKeyUCS4 (V51) is used
 * when available: MapRawKey returns bytes in the keymap's ANSI codepage, so
 * ä/ö/ü/ß (and anything outside 7-bit ASCII) came out as single bytes that
 * were then interpreted as U+00E4-style code points -- correct only for
 * Latin-1 keymaps and never for UTF-8 ones.  Dead keys are resolved by the
 * library from the two previous raw key downs, which have to be supplied in
 * the event's ie_Prev1/2 position bytes. */
bool
MapRawKeyText(const struct InputEvent& aEvent, MappedText& aText)
{
  static bool sLoggedKeymap = false;
  if (!sLoggedKeymap) {
    sLoggedKeymap = true;
    MorphOSTrace("keymap: base=%p version=%d ucs4=%d", (void*)KeymapBase,
                 KeymapBase ? (int)KeymapBase->lib_Version : 0,
                 KeymapBase && KeymapBase->lib_Version >= 51);
  }

  if (KeymapBase && KeymapBase->lib_Version >= 51) {
    WCHAR buffer[8];
    WORD count = MapRawKeyUCS4(&aEvent, buffer,
                               sizeof(buffer) / sizeof(buffer[0]), nullptr);
    if (count <= 0) {
      return false;
    }
    AppendUCS4(static_cast<uint32_t>(buffer[0]), aText);
    return true;
  }

  char buffer[8];
  WORD count = MapRawKey(&aEvent, buffer, sizeof(buffer), nullptr);
  if (count <= 0) {
    return false;
  }
  AppendUCS4(static_cast<unsigned char>(buffer[0]), aText);
  return true;
}

} // namespace

nsWindow::nsWindow()
  : mWindow(nullptr)
  , mNativeParent(nullptr)
  , mScreen(nullptr)
  , mAppShell(nullptr)
  , mMuiWindow(nullptr)
  , mMuiArea(nullptr)
  , mNativeMenuBar(nullptr)
  , mMuiWindowID(0)
  , mAreaLeft(0)
  , mAreaTop(0)
  , mAreaWidth(0)
  , mAreaHeight(0)
  , mHasPendingBlit(false)
  , mMuiIconified(false)
  , mPendingShowNotify(false)
  , mPendingShowResized(false)
  , mLastMousePoint(0, 0)
  , mLastClickPoint(0, 0)
  , mLastClickSeconds(0)
  , mLastClickMicros(0)
  , mClickCount(0)
  , mLastClickButton(-1)
  , mPrev1DownCode(0)
  , mPrev1DownQual(0)
  , mPrev2DownCode(0)
  , mPrev2DownQual(0)
  , mNextWindow(nullptr)
  , mOverlay(nullptr)
  , mOverlayOwner(nullptr)
  , mOverlaySrcWidth(0)
  , mOverlaySrcHeight(0)
  , mOverlayKey(static_cast<uint32_t>(-1))
  , mOverlayMaxWidth(0)
  , mOverlayProbed(false)
  , mOverlayAttached(false)
  , mOverlayKeyOnNative(false)
  , mOverlayExcludeKey(false)
  , mOverlayAsked(false)
  , mOverlayLive(false)
  , mOverlaySerial(0)
  , mOverlayUnavailable(false)
  , mSizeModeBeforeFullscreen(nsSizeMode_Normal)
  , mHasFullscreenGeometry(false)
  , mOriginalOuterX(0)
  , mOriginalOuterY(0)
  , mOriginalClientW(0)
  , mOriginalClientH(0)
  , mFullscreenBorderless(false)
  , mNativePointerType(POINTERTYPE_NORMAL)
  , mHasNormalBounds(false)
  , mPendingMaximize(false)
  , mSizeModeBeforeMinimize(nsSizeMode_Normal)
  , mAppIcon(nullptr)
  , mAppIconDiskObj(nullptr)
  , mAppWindow(nullptr)
  , mIsDestroyed(false)
  , mCreated(false)
  , mIsShown(false)
  , mIsModal(false)
  , mIsTransparent(false)
  , mNativeSnapshotCurrent(false)
  , mNativeSnapshotGeneration(0)
  , mEnabled(true)
  , mMouseInside(false)
  , mSuspendedForScreenClose(false)
  , mSuspendedHadWindow(false)
  , mSuspendedFullscreenBorderless(false)
  , mSuspendedTransparent(false)
  , mSuspendedOuterX(0)
  , mSuspendedOuterY(0)
  , mSuspendedOuterW(0)
  , mSuspendedOuterH(0)
  , mSuspendedBorderW(0)
  , mSuspendedBorderH(0)
  , mSuspendedClientW(0)
  , mSuspendedClientH(0)
{
  if (PaintWallEnabled()) {
    static const bool registered = PaintWallInit();
    (void)registered;
  }
}

nsWindow::~nsWindow()
{
  CancelDeferredResize();
  mLiveResizeTimer = nullptr;
  Destroy();
  mSurface.Free();
  UnregisterWindow();
}

NS_IMPL_ISUPPORTS_INHERITED0(nsWindow, nsBaseWidget)

void
nsWindow::RegisterWindow()
{
  MOZ_ASSERT(!mNextWindow);
  mNextWindow = sWindowList;
  sWindowList = this;
}

void
nsWindow::UnregisterWindow()
{
  if (sWindowList == this) {
    sWindowList = mNextWindow;
  } else {
    for (nsWindow* window = sWindowList; window; window = window->mNextWindow) {
      if (window->mNextWindow == this) {
        window->mNextWindow = mNextWindow;
        break;
      }
    }
  }
  mNextWindow = nullptr;
}

/* static */ nsWindow*
nsWindow::FindWindow(struct Window* aNativeWindow)
{
  for (nsWindow* window = sWindowList; window; window = window->mNextWindow) {
    if (window->mWindow == aNativeWindow) {
      return window;
    }
  }
  return nullptr;
}

/* static */ nsWindow*
nsWindow::FindWindowByPtr(void* aPtr)
{
  for (nsWindow* window = sWindowList; window; window = window->mNextWindow) {
    if (window == aPtr) {
      return window;
    }
  }
  return nullptr;
}

/* static */ nsWindow*
nsWindow::FindWindowByWidget(nsIWidget* aWidget)
{
  if (!aWidget) {
    return nullptr;
  }
  for (nsWindow* window = sWindowList; window; window = window->mNextWindow) {
    if (static_cast<nsIWidget*>(window) == aWidget) {
      return window;
    }
  }
  return nullptr;
}

void
nsWindow::SetNativeMenuBar(nsNativeMenuBarMorphOS* aMenuBar)
{
  if (mNativeMenuBar == aMenuBar) {
    return;
  }
  if (mNativeMenuBar) {
    mNativeMenuBar->Destroy();
    NS_RELEASE(mNativeMenuBar);
  }
  mNativeMenuBar = aMenuBar;
  NS_IF_ADDREF(mNativeMenuBar);
}

// High-frequency paint tracing is available for diagnosis, but formatting each
// event needlessly fills the bounded startup trace during normal browsing.
static bool
TracePaintEnabled()
{
  static const bool enabled = getenv("MOZ_MORPHOS_TRACE_PAINT") != nullptr;
  return enabled;
}

/* static */ void
nsWindow::PaintDirtyWindows()
{
  if (!sWindowList) {
    return;
  }

  // Snapshot with a strong reference: painting can destroy windows (through
  // RequestWindowClose) and thus unlink them from the list.
  AutoTArray<RefPtr<nsWindow>, 4> windows;
  for (nsWindow* window = sWindowList; window; window = window->mNextWindow) {
    if (!window->mDirtyRegion.IsEmpty()) {
      windows.AppendElement(window);
    }
  }

  if (TracePaintEnabled()) {
    MorphOSTrace("paint-dirty: %d window(s)", (int)windows.Length());
  }
  for (auto& window : windows) {
    window->PaintDirtyRegion();
  }
}

void
nsWindow::PaintDirtyRegion()
{
  if (mIsDestroyed || mDirtyRegion.IsEmpty()) {
    return;
  }

  if (mResizeRetryDelayMs && !mLiveResizeTimer) {
    ScheduleDeferredResize(true);
  }

  // Reset before painting: PaintWindow invalidates new areas as it goes.
  LayoutDeviceIntRegion region = mDirtyRegion;
  mDirtyRegion.SetEmpty();

  Paint(region);
}

struct Screen*
nsWindow::ResolveParentScreen() const
{
  for (nsIWidget* p = mParent; p; p = p->GetParent()) {
    struct Window* nativeWin =
      static_cast<struct Window*>(p->GetNativeData(NS_NATIVE_WINDOW));
    struct Screen* scr =
      static_cast<struct Screen*>(p->GetNativeData(NS_NATIVE_DISPLAY));
    if (nativeWin && scr) {
      return scr;
    }
  }
  if (mNativeParent && mNativeParent->WScreen) {
    return mNativeParent->WScreen;
  }
  for (nsWindow* win = sWindowList; win; win = win->mNextWindow) {
    if (!win->mIsDestroyed && win->mWindowType == eWindowType_toplevel &&
        win->mWindow && win->mScreen) {
      return win->mScreen;
    }
  }
  return nullptr;
}

void*
nsWindow::ResolveParentMUIWindow() const
{
  for (nsIWidget* p = mParent; p; p = p->GetParent()) {
    struct Window* nativeWin =
      static_cast<struct Window*>(p->GetNativeData(NS_NATIVE_WINDOW));
    if (nativeWin) {
      if (nsWindow* win = FindWindow(nativeWin)) {
        if (win->mMuiWindow && MorphOSMUI::IsWindowOpen(win->mMuiWindow)) {
          return win->mMuiWindow;
        }
      }
    }
  }
  return MorphOSMUI::GetActiveOrPrimaryWindow();
}

uint32_t
nsWindow::AllocateMUIWindowID() const
{
  if (mWindowType != eWindowType_toplevel) {
    return 0;
  }
  static const uint32_t kIds[] = {
    (uint32_t('B') << 24) | (uint32_t('F') << 16) | (uint32_t('M') << 8) | uint32_t('N'),
    (uint32_t('B') << 24) | (uint32_t('F') << 16) | (uint32_t('W') << 8) | uint32_t('2'),
    (uint32_t('B') << 24) | (uint32_t('F') << 16) | (uint32_t('W') << 8) | uint32_t('3'),
    (uint32_t('B') << 24) | (uint32_t('F') << 16) | (uint32_t('W') << 8) | uint32_t('4'),
    (uint32_t('B') << 24) | (uint32_t('F') << 16) | (uint32_t('W') << 8) | uint32_t('5'),
    (uint32_t('B') << 24) | (uint32_t('F') << 16) | (uint32_t('W') << 8) | uint32_t('6'),
    (uint32_t('B') << 24) | (uint32_t('F') << 16) | (uint32_t('W') << 8) | uint32_t('7'),
    (uint32_t('B') << 24) | (uint32_t('F') << 16) | (uint32_t('W') << 8) | uint32_t('8'),
    (uint32_t('B') << 24) | (uint32_t('F') << 16) | (uint32_t('W') << 8) | uint32_t('9'),
  };
  for (uint32_t candidate : kIds) {
    bool inUse = false;
    for (nsWindow* win = sWindowList; win; win = win->mNextWindow) {
      if (!win->mIsDestroyed && win->mMuiWindow && win->mMuiWindowID == candidate) {
        inUse = true;
        break;
      }
    }
    if (!inUse) {
      return candidate;
    }
  }
  return 0;
}

nsresult
nsWindow::Create(nsIWidget* aParent, nsNativeWidget aNativeParent,
                 const LayoutDeviceIntRect& aRect, nsWidgetInitData* aInitData)
{
  MOZ_ASSERT(!mCreated);
  MOZ_ASSERT(!mWindow);

  BaseCreate(aParent, aInitData);
  MorphOSTrace("window-create type=%d %dx%d+%d+%d", (int)mWindowType,
               aRect.width, aRect.height, aRect.x, aRect.y);
  mParent = aParent;
  mNativeParent = static_cast<struct Window*>(aNativeParent);
  if (!mParent && mNativeParent) {
    if (nsWindow* owner = FindWindow(mNativeParent)) {
      mParent = owner;
      mNativeParent = nullptr;
    }
  }
  mBounds = aRect;

  if (!aParent && !aNativeParent && mWindowType == eWindowType_child) {
    // Create() called with neither a parent nor a window type: the callers
    // that matter (nsWebShellWindow, the M4 harness) always pass a type, this
    // only keeps a bare Create() from making an unusable child widget.
    mWindowType = eWindowType_toplevel;
  }

  if ((mWindowType == eWindowType_toplevel || mWindowType == eWindowType_dialog ||
       mWindowType == eWindowType_invisible) &&
      (mBounds.width <= 1 || mBounds.height <= 1)) {
    /* XUL windows without an explicit size arrive here as 1x1 (the size comes
     * from persisted attributes that a fresh profile does not have yet), which
     * leaves nothing to lay out or paint.  Give them the size the browser was
     * asked for on the command line, or a usable default. */
    mBounds.width = 900;
    mBounds.height = 700;
    MorphOSTrace("window-create: 1x1 request promoted to %dx%d",
                 (int)mBounds.width, (int)mBounds.height);
  }

  mCreated = true;
  /* Non-invisible windows are opened natively visible (no WFLG_HIDDEN,
   * WA_Activate), so the widget really is on screen from this point on.  If
   * mIsShown stayed false, nsViewManager::FlushDirtyRegionToWidget() would
   * drop every layout invalidation ("If the widget is hidden, it don't cover
   * nothing") and nothing would ever be painted until a Show() that depends
   * on the chrome load completing.  The invisible window has no native window
   * but its BitMap must still receive those paints. */
  mIsShown = true;

  mAppShell = nsAppShell::GetInstance();

  if (mWindowType == eWindowType_child) {
    // M4: a virtual child.  It has no native window, the content document of
    // the top-level window paints into the parent's buffer (see the plan's
    // section 0 and open question 9).
    return NS_OK;
  }

  if (!mAppShell || !mAppShell->GetMsgPort()) {
    // No app shell means no IDCMP port and no event loop; nothing to create.
    return NS_ERROR_FAILURE;
  }

  // Top-level and dialog windows use native MUI (Window.mui + BlueFoxArea)
  // when MUI is active; popups stay lightweight borderless Intuition windows.
  if ((mWindowType == eWindowType_toplevel || mWindowType == eWindowType_dialog) &&
      MorphOSMUI::IsActive()) {
    if (mTitle.IsEmpty()) {
      mTitle.AssignLiteral("BlueFox");
    }
    MorphOSMUIWindowConfig cfg;
    cfg.owner = this;
    cfg.title = mTitle.get();
    cfg.windowID = AllocateMUIWindowID();
    cfg.refWindow = (mWindowType == eWindowType_dialog)
      ? ResolveParentMUIWindow() : nullptr;
    cfg.width = std::max<int32_t>(mBounds.width, 1);
    cfg.height = std::max<int32_t>(mBounds.height, 1);
    cfg.minWidth = std::min<int32_t>(160, cfg.width);
    cfg.minHeight = std::min<int32_t>(120, cfg.height);
    cfg.hasInitialPos = (mBounds.x > 0 || mBounds.y > 0);
    cfg.left = std::max<int32_t>(0, mBounds.x);
    cfg.top = std::max<int32_t>(0, mBounds.y);
    cfg.appWindow = (mWindowType == eWindowType_toplevel);
    cfg.disableCloseKey = (mWindowType == eWindowType_toplevel);

    if (mBorderStyle == eBorderStyle_default || mBorderStyle == eBorderStyle_all) {
      cfg.closeGadget = true;
      cfg.depthGadget = true;
      cfg.dragBar = true;
      cfg.sizeGadget = true;
    } else {
      cfg.dragBar = (mBorderStyle & eBorderStyle_title) != 0;
      cfg.closeGadget = (mBorderStyle & eBorderStyle_close) != 0;
      cfg.sizeGadget = (mBorderStyle & eBorderStyle_resizeh) != 0;
      cfg.depthGadget =
        ((mBorderStyle & eBorderStyle_border) != 0) || cfg.sizeGadget;
    }

    if (MorphOSMUI::CreateWindow(cfg, &mMuiWindow, &mMuiArea)) {
      mMuiWindowID = cfg.windowID;
      RegisterWindow();
      MorphOSMUI::SetWindowOpen(mMuiWindow, true);
      if (mWindow || MorphOSMUI::IsIconified()) {
        if (mWindowType == eWindowType_toplevel) {
          mNormalBounds = mBounds;
          mHasNormalBounds = true;
        }
        MorphOSTrace("window-create: mui win=%p native=%p %dx%d",
                     mMuiWindow, (void*)mWindow,
                     (int)mBounds.width, (int)mBounds.height);
        return NS_OK;
      }
      // MUI failed to open the Intuition window; clean up and fall back.
      MorphOSTrace("window-create: MUI Window open failed, falling back");
      UnregisterWindow();
      void* muiWin = mMuiWindow;
      void* muiArea = mMuiArea;
      mMuiWindow = nullptr;
      mMuiArea = nullptr;
      mMuiWindowID = 0;
      MorphOSMUI::DestroyWindow(muiWin, muiArea);
    }
  }

  if (sScreenSuspended) {
    // Defer native window open until screennotify reports screen reopen so we
    // never call LockPubScreen/OpenWindowTags while Ambient is closing it.
    mSuspendedForScreenClose = true;
    mSuspendedHadWindow = (mWindowType != eWindowType_invisible);
    mSuspendedFullscreenBorderless = false;
    mSuspendedTransparent =
      (mWindowType == eWindowType_popup && aInitData &&
       aInitData->mSupportTranslucency);
    mSuspendedOuterX = mBounds.x;
    mSuspendedOuterY = mBounds.y;
    mSuspendedClientW = std::max<int32_t>(mBounds.width, 1);
    mSuspendedClientH = std::max<int32_t>(mBounds.height, 1);
    mSuspendedOuterW = mSuspendedClientW;
    mSuspendedOuterH = mSuspendedClientH;
    mSuspendedBorderW = 0;
    mSuspendedBorderH = 0;
    RegisterWindow();
    return NS_OK;
  }

  bool isPopup = (mWindowType == eWindowType_popup);
  bool lockedPubScreen = false;
  struct Screen* screen = isPopup ? ResolveParentScreen() : nullptr;
  if (!screen) {
    screen = LockPubScreen(nullptr);
    lockedPubScreen = (screen != nullptr);
  }
  if (!screen) {
    return NS_ERROR_FAILURE;
  }

  // Cached for GetNativeData(NS_NATIVE_DISPLAY) and the back buffer; a public
  // screen cannot disappear while a window of ours lives on it.
  mScreen = screen;

  if (mWindowType == eWindowType_invisible) {
    ReallocateSurface();
    MorphOSTrace("window-create: invisible, no native window, surface=%d",
                 (int)mSurface.IsValid());
    if (lockedPubScreen) {
      UnlockPubScreen(nullptr, screen);
    }
    RegisterWindow();
    return NS_OK;
  }

  /* Gecko creates popups with an empty rectangle and sizes them when they
   * are shown; Intuition refuses a borderless window with a zero inner size
   * (OpenWindowTags returns NULL and Gecko never retries -- no tooltip or
   * autocomplete popup can exist), so open it at 1x1 (resized right after by
   * nsView).  A 1x1 window is accepted (verified with a native probe). */
  int32_t openWidth = std::max<int32_t>(mBounds.width, 1);
  int32_t openHeight = std::max<int32_t>(mBounds.height, 1);
  ULONG windowFlags = NativeFlagsForBorderStyle(mBorderStyle, mWindowType);
  const int32_t barH = ScreenTitlebarHeight(screen);
  const bool isTopLevelFramed =
    (mWindowType == eWindowType_toplevel && (windowFlags & WFLG_SIZEGADGET));

  int32_t openLeft = mBounds.x;
  int32_t openTop = mBounds.y;
  if (!isPopup) {
    // Keep framed windows out from behind the Ambient screen titlebar.
    if (openTop < barH) {
      openTop = barH;
    }
    if (openLeft < 0) {
      openLeft = 0;
    }
    if (openLeft + openWidth > screen->Width) {
      openLeft = std::max<int32_t>(0, screen->Width - openWidth);
    }
    if (openTop + openHeight > screen->Height) {
      openTop = std::max<int32_t>(barH, screen->Height - openHeight);
    }
  }

  WORD zoomBox[4] = {
    0,
    static_cast<WORD>(barH),
    static_cast<WORD>(screen->Width),
    static_cast<WORD>(std::max<int32_t>(screen->Height - barH, 1))
  };

  if (isPopup) {
    MorphOSInputTrace("popup-create: request %dx%d+%d+%d (rect %dx%d)",
                      (int)openWidth, (int)openHeight, (int)mBounds.x,
                      (int)mBounds.y, (int)mBounds.width, (int)mBounds.height);
  }

  mWindow = OpenWindowTags(
    nullptr,
    WA_PubScreen, reinterpret_cast<ULONG>(screen),
    WA_Left, openLeft,
    WA_Top, openTop,
    WA_InnerWidth, openWidth,
    WA_InnerHeight, openHeight,
    // Without explicit limits Intuition fixes both bounds at the opening size.
    WA_MinWidth, 1,
    WA_MinHeight, 1,
    WA_MaxWidth, 0xffff,
    WA_MaxHeight, 0xffff,
    isTopLevelFramed ? WA_Zoom : TAG_IGNORE, reinterpret_cast<ULONG>(zoomBox),
    isTopLevelFramed ? WA_ExtraGadget_Iconify : TAG_IGNORE, TRUE,
    // Even an empty title reserves a native title bar on a borderless window.
    WA_Title, isPopup ? 0 : reinterpret_cast<ULONG>(mTitle.get()),
    // Open question 4: passing WA_SkinInfo (with a null SkinInfo, which the
    // SDK allows) declares the window skin compliant; the real client origin
    // is then read from win->BorderLeft/BorderTop below.
    WA_SkinInfo, static_cast<ULONG>(0),
    WA_UserPort, reinterpret_cast<ULONG>(mAppShell->GetMsgPort()),
    WA_IDCMP, kIDCMPFlags,
    WA_Flags, windowFlags,
    // WA_Activate only controls initial activation; a toolbar window does
    // not take activation from the owner when clicked or shown again (the
    // toplevel gets no INACTIVEWINDOW), although the popup's own window is
    // sent an INACTIVEWINDOW after each show.
    WA_ToolbarWindow, isPopup ? TRUE : FALSE,
    WA_HasAlpha, FALSE,
    WA_Activate, isPopup ? FALSE : TRUE,
    TAG_DONE);

  if (!mWindow) {
    MorphOSTrace("window-create: OpenWindowTags failed");
    MorphOSInputTrace("popup-create: FAILED type=%d %dx%d+%d+%d",
                      (int)mWindowType, (int)openWidth, (int)openHeight,
                      (int)mBounds.x, (int)mBounds.y);
    if (lockedPubScreen) {
      UnlockPubScreen(nullptr, screen);
    }
    mScreen = nullptr;
    return NS_ERROR_FAILURE;
  }
  MorphOSTrace("window-create: win=%p %dx%d", (void*)mWindow,
               (int)mWindow->Width, (int)mWindow->Height);

  if (isPopup) {
    /* The window stays visible from creation (as it always has for menus).
     * Paint() rebuilds the layer tree for popups so the first real frame is
     * not skipped as an "empty transaction" (see the comment there). */
    MorphOSInputTrace("popup-create: win=%p requested=%dx%d+%d+%d opened=%dx%d",
                      (void*)mWindow, (int)mBounds.width, (int)mBounds.height,
                      (int)mBounds.x, (int)mBounds.y, (int)mWindow->Width,
                      (int)mWindow->Height);
  }

  // The window is created with a client size of mBounds size; on resizes
  // both edges are recomputed from the border values (open question 4).
  mBounds.SetRect(mWindow->LeftEdge + mWindow->BorderLeft,
                  mWindow->TopEdge + mWindow->BorderTop,
                  std::max<int32_t>(mWindow->Width - mWindow->BorderLeft -
                                      mWindow->BorderRight, 0),
                  std::max<int32_t>(mWindow->Height - mWindow->BorderTop -
                                      mWindow->BorderBottom, 0));
  if (mWindowType == eWindowType_toplevel) {
    mNormalBounds = mBounds;
    mHasNormalBounds = true;
  }

  UpdateNativeSizeConstraints();
  PrepareNativeResize();
  if (isPopup && aInitData && aInitData->mSupportTranslucency) {
    SetTransparencyMode(eTransparencyTransparent);
  }
  MorphOSTrace("window-create: surface valid=%d", (int)mSurface.IsValid());

  if (lockedPubScreen) {
    UnlockPubScreen(nullptr, screen);
  }

  RegisterWindow();
  RegisterAppWindow();
  return NS_OK;
}

void
nsWindow::CloseNativeWindow(struct Window* aWin)
{
  if (!aWin) {
    return;
  }
  if (mAppShell) {
    // Stop delivery before CloseWindow frees the window's message pool.
    struct MsgPort* port = mAppShell->GetMsgPort();
    if (port) {
      Forbid();
      struct Node* node = port->mp_MsgList.lh_Head;
      while (node->ln_Succ) {
        struct Node* next = node->ln_Succ;
        struct IntuiMessage* intuiMessage =
          reinterpret_cast<struct IntuiMessage*>(node);
        if (intuiMessage->IDCMPWindow == aWin) {
          Remove(node);
          ReplyMsg(&intuiMessage->ExecMessage);
        }
        node = next;
      }
      aWin->UserPort = nullptr;
      ModifyIDCMP(aWin, 0);
      Permit();
    }
  }
  CloseWindow(aWin);
}

void
nsWindow::Destroy()
{
  if (mIsDestroyed || !mCreated) {
    return;
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);

  MorphOSTrace("window-destroy");
  mIsDestroyed = true;
  mCreated = false;
  CancelDeferredResize();
  mLiveResizeTimer = nullptr;
  InvalidateNativeSnapshot();

  // Need to clean our LayerManager up while still alive.
  if (mLayerManager) {
    mLayerManager->Destroy();
  }
  mLayerManager = nullptr;

  struct Window* win = mWindow;
  void* muiWin = mMuiWindow;
  void* muiArea = mMuiArea;
  const bool hadBorderlessFS = mFullscreenBorderless;
  UnregisterWindow();
  if (mNativeMenuBar) {
    mNativeMenuBar->Destroy();
    NS_RELEASE(mNativeMenuBar);
  }
  RemoveAppIconResources();
  UnregisterAppWindow();

  // The plane is a screen resource that outlives the window's layers: detach
  // it (so nothing keeps scanning a freed buffer) and delete the handle before
  // CloseWindow frees the window the layer was attached to.
  OverlayDetach(true);

  mWindow = nullptr;
  mFullscreenBorderless = false;
  mMuiWindow = nullptr;
  mMuiArea = nullptr;
  mMuiWindowID = 0;
  mHasPendingBlit = false;
  mPendingBlitRegion.SetEmpty();

  if (muiWin) {
    if (hadBorderlessFS && win) {
      CloseNativeWindow(win);
    }
    MorphOSMUI::DestroyWindow(muiWin, muiArea);
  } else if (win) {
    CloseNativeWindow(win);
  }

  mSurface.Free();
  mAlphaSurface.Free();
  mIsTransparent = false;
  mSuspendedForScreenClose = false;
  mScreen = nullptr;
  mDirtyRegion.SetEmpty();

  // Save until last because OnDestroy() may cause us to be deleted.
  OnDestroy();
}

/* static */ void
nsWindow::CloseAllAtExit()
{
  // Release native Intuition, MUI, Workbench, overlay, and surface resources
  // only; XPCOM may already be torn down during atexit(), so skip OnDestroy().
  while (sWindowList) {
    nsWindow* window = sWindowList;
    window->UnregisterWindow();
    if (window->mNativeMenuBar) {
      window->mNativeMenuBar->DetachForExit();
      window->mNativeMenuBar = nullptr;
    }
    window->mIsDestroyed = true;
    window->mCreated = false;
    window->InvalidateNativeSnapshot();
    window->RemoveAppIconResources();
    window->UnregisterAppWindow();
    window->OverlayDetach(true);
    struct Window* win = window->mWindow;
    void* muiWin = window->mMuiWindow;
    void* muiArea = window->mMuiArea;
    const bool hadBorderlessFS = window->mFullscreenBorderless;
    window->mWindow = nullptr;
    window->mFullscreenBorderless = false;
    window->mMuiWindow = nullptr;
    window->mMuiArea = nullptr;
    window->mMuiWindowID = 0;
    window->mHasPendingBlit = false;
    window->mPendingBlitRegion.SetEmpty();
    if (muiWin) {
      if (hadBorderlessFS && win) {
        window->CloseNativeWindow(win);
      }
      MorphOSMUI::DestroyWindow(muiWin, muiArea);
    } else if (win) {
      window->CloseNativeWindow(win);
    }
    window->mSurface.Free();
    window->mAlphaSurface.Free();
    window->mIsTransparent = false;
    window->mSuspendedForScreenClose = false;
    window->mScreen = nullptr;
    window->mDirtyRegion.SetEmpty();
  }
  if (CGXVideoBase) {
    CloseLibrary(CGXVideoBase);
    CGXVideoBase = nullptr;
  }
}

/* static */ void
nsWindow::SuspendAllForScreenClose()
{
  sScreenSuspended = true;
  for (nsWindow* window = sWindowList; window; window = window->mNextWindow) {
    if (window->mIsDestroyed || window->mSuspendedForScreenClose) {
      continue;
    }
    // MUI manages screen close/reopen for its own windows via
    // MUIA_Application_UseScreenNotify (MUIM_Hide / MUIM_Show).
    if (window->mMuiWindow && !window->mFullscreenBorderless) {
      continue;
    }
    if (!window->mWindow && !window->mScreen) {
      continue;
    }

    window->mSuspendedForScreenClose = true;
    window->mSuspendedHadWindow = (window->mWindow != nullptr);
    window->mSuspendedFullscreenBorderless = window->mFullscreenBorderless;
    window->mSuspendedTransparent = window->mIsTransparent;
    if (window->mWindow) {
      window->mSuspendedOuterX = window->mWindow->LeftEdge;
      window->mSuspendedOuterY = window->mWindow->TopEdge;
      window->mSuspendedOuterW = std::max<int32_t>(window->mWindow->Width, 1);
      window->mSuspendedOuterH = std::max<int32_t>(window->mWindow->Height, 1);
      window->mSuspendedBorderW =
        window->mWindow->BorderLeft + window->mWindow->BorderRight;
      window->mSuspendedBorderH =
        window->mWindow->BorderTop + window->mWindow->BorderBottom;
      window->mSuspendedClientW = std::max<int32_t>(
        window->mSuspendedOuterW - window->mSuspendedBorderW, 1);
      window->mSuspendedClientH = std::max<int32_t>(
        window->mSuspendedOuterH - window->mSuspendedBorderH, 1);
    } else {
      window->mSuspendedOuterX = window->mBounds.x;
      window->mSuspendedOuterY = window->mBounds.y;
      window->mSuspendedClientW = std::max<int32_t>(window->mBounds.width, 1);
      window->mSuspendedClientH = std::max<int32_t>(window->mBounds.height, 1);
      window->mSuspendedOuterW = window->mSuspendedClientW;
      window->mSuspendedOuterH = window->mSuspendedClientH;
      window->mSuspendedBorderW = 0;
      window->mSuspendedBorderH = 0;
    }

    window->InvalidateNativeSnapshot();
    window->OverlayDetach(true);
    window->mOverlayProbed = false;
    window->mOverlayUnavailable = false;
    window->mSurface.Free();
    window->mAlphaSurface.Free();
    window->UnregisterAppWindow();
    if (window->mWindow) {
      struct Window* win = window->mWindow;
      window->mWindow = nullptr;
      window->mFullscreenBorderless = false;
      window->CloseNativeWindow(win);
    }
    window->mIsTransparent = false;
    window->mScreen = nullptr;
    window->mDirtyRegion.SetEmpty();
  }
}

/* static */ void
nsWindow::ResumeAllAfterScreenOpen()
{
  sScreenSuspended = false;

  nsTArray<RefPtr<nsWindow>> suspended;
  for (nsWindow* window = sWindowList; window; window = window->mNextWindow) {
    if (!window->mIsDestroyed && window->mSuspendedForScreenClose) {
      suspended.AppendElement(window);
    }
  }
  if (suspended.IsEmpty()) {
    return;
  }

  struct Screen* screen = LockPubScreen(nullptr);
  if (!screen) {
    return;
  }

  struct ResumedWindow {
    RefPtr<nsWindow> window;
    bool resized;
    int32_t width;
    int32_t height;
    bool invalidate;
  };
  nsTArray<ResumedWindow> resumed;

  const int32_t barH = ScreenTitlebarHeight(screen);

  for (size_t i = 0; i < suspended.Length(); ++i) {
    RefPtr<nsWindow> window = suspended[i];
    if (window->mIsDestroyed || !window->mSuspendedForScreenClose) {
      continue;
    }
    window->mScreen = screen;
    window->mOverlayProbed = false;
    window->mOverlayUnavailable = false;

    if (window->mWindowType == eWindowType_invisible ||
        !window->mSuspendedHadWindow || !window->mAppShell ||
        !window->mAppShell->GetMsgPort()) {
      window->mSuspendedForScreenClose = false;
      window->ReallocateSurface();
      continue;
    }

    const bool isPopup = (window->mWindowType == eWindowType_popup);
    struct Window* newWin = nullptr;

    if (window->mSuspendedFullscreenBorderless) {
      const ULONG fsFlags =
        WFLG_BORDERLESS | WFLG_SIMPLE_REFRESH | WFLG_REPORTMOUSE | WFLG_RMBTRAP;
      newWin = OpenWindowTags(
        nullptr,
        WA_PubScreen, reinterpret_cast<ULONG>(screen),
        WA_Left, 0,
        WA_Top, 0,
        WA_Width, screen->Width,
        WA_Height, screen->Height,
        WA_MinWidth, 1,
        WA_MinHeight, 1,
        WA_MaxWidth, 0xffff,
        WA_MaxHeight, 0xffff,
        WA_Title, static_cast<ULONG>(0),
        WA_SkinInfo, static_cast<ULONG>(0),
        WA_UserPort, reinterpret_cast<ULONG>(window->mAppShell->GetMsgPort()),
        WA_IDCMP, kIDCMPFlags,
        WA_Flags, fsFlags,
        WA_HasAlpha, FALSE,
        WA_Activate, FALSE,
        TAG_DONE);
      if (newWin) {
        window->mFullscreenBorderless = true;
      }
    }

    if (!newWin && window->mMuiWindow) {
      // Never open a raw framed Intuition window on a MUI-backed widget:
      // Destroy() only closes mWindow when mFullscreenBorderless is true.
      window->mSuspendedForScreenClose = false;
      window->mFullscreenBorderless = false;
      window->mHasFullscreenGeometry = false;
      if (window->mSizeMode == nsSizeMode_Fullscreen) {
        window->mSizeMode = window->mSizeModeBeforeFullscreen;
      }
      if (window->mIsShown) {
        MorphOSMUI::SetWindowOpen(window->mMuiWindow, true);
      }
      continue;
    }

    if (!newWin) {
      ULONG windowFlags =
        NativeFlagsForBorderStyle(window->mBorderStyle, window->mWindowType) &
        ~WFLG_ACTIVATE;
      const bool isTopLevelFramed =
        (window->mWindowType == eWindowType_toplevel &&
         (windowFlags & WFLG_SIZEGADGET));
      const int32_t borderW = std::max<int32_t>(window->mSuspendedBorderW, 0);
      const int32_t borderH = std::max<int32_t>(window->mSuspendedBorderH, 0);
      const int32_t maxOuterW = std::max<int32_t>(screen->Width, 1);
      const int32_t maxOuterH = std::max<int32_t>(screen->Height - barH, 1);
      int32_t openW = std::max<int32_t>(window->mSuspendedClientW, 1);
      int32_t openH = std::max<int32_t>(window->mSuspendedClientH, 1);
      int32_t openOuterW = std::max<int32_t>(
        window->mSuspendedOuterW > 0 ? window->mSuspendedOuterW
                                     : (openW + borderW), 1);
      int32_t openOuterH = std::max<int32_t>(
        window->mSuspendedOuterH > 0 ? window->mSuspendedOuterH
                                     : (openH + borderH), 1);
      int32_t openLeft = window->mSuspendedOuterX;
      int32_t openTop = window->mSuspendedOuterY;

      if (!isPopup) {
        const int32_t maxInnerW = std::max<int32_t>(maxOuterW - borderW, 1);
        const int32_t maxInnerH = std::max<int32_t>(maxOuterH - borderH, 1);
        if (openW > maxInnerW) {
          openW = maxInnerW;
        }
        if (openH > maxInnerH) {
          openH = maxInnerH;
        }
        if (openOuterW > maxOuterW) {
          openOuterW = maxOuterW;
        }
        if (openOuterH > maxOuterH) {
          openOuterH = maxOuterH;
        }
        const int32_t clampedOuterW = std::min<int32_t>(openW + borderW, maxOuterW);
        const int32_t clampedOuterH = std::min<int32_t>(openH + borderH, maxOuterH);
        if (openTop < barH) {
          openTop = barH;
        }
        if (openLeft < 0) {
          openLeft = 0;
        }
        if (openLeft + clampedOuterW > screen->Width) {
          openLeft = std::max<int32_t>(0, screen->Width - clampedOuterW);
        }
        if (openTop + clampedOuterH > screen->Height) {
          openTop = std::max<int32_t>(barH, screen->Height - clampedOuterH);
        }
      }

      WORD zoomBox[4] = {
        0,
        static_cast<WORD>(barH),
        static_cast<WORD>(screen->Width),
        static_cast<WORD>(maxOuterH)
      };

      newWin = OpenWindowTags(
        nullptr,
        WA_PubScreen, reinterpret_cast<ULONG>(screen),
        WA_Left, openLeft,
        WA_Top, openTop,
        WA_InnerWidth, openW,
        WA_InnerHeight, openH,
        WA_MinWidth, 1,
        WA_MinHeight, 1,
        WA_MaxWidth, 0xffff,
        WA_MaxHeight, 0xffff,
        isTopLevelFramed ? WA_Zoom : TAG_IGNORE, reinterpret_cast<ULONG>(zoomBox),
        isTopLevelFramed ? WA_ExtraGadget_Iconify : TAG_IGNORE, TRUE,
        WA_Title, isPopup ? 0 : reinterpret_cast<ULONG>(window->mTitle.get()),
        WA_SkinInfo, static_cast<ULONG>(0),
        WA_UserPort, reinterpret_cast<ULONG>(window->mAppShell->GetMsgPort()),
        WA_IDCMP, kIDCMPFlags,
        WA_Flags, windowFlags,
        WA_ToolbarWindow, isPopup ? TRUE : FALSE,
        WA_HasAlpha, FALSE,
        WA_Activate, (!isPopup && window->mIsShown) ? TRUE : FALSE,
        TAG_DONE);

      if (!newWin) {
        // Fallback to screen-clamped outer bounds if skin borders grew on the
        // reopened screen mode.
        int32_t fallbackLeft = isPopup ? openLeft : 0;
        int32_t fallbackTop = isPopup ? openTop : barH;
        if (!isPopup) {
          fallbackLeft = std::max<int32_t>(
            0, std::min<int32_t>(openLeft, screen->Width - openOuterW));
          fallbackTop = std::max<int32_t>(
            barH, std::min<int32_t>(openTop, screen->Height - openOuterH));
        }
        newWin = OpenWindowTags(
          nullptr,
          WA_PubScreen, reinterpret_cast<ULONG>(screen),
          WA_Left, fallbackLeft,
          WA_Top, fallbackTop,
          WA_Width, openOuterW,
          WA_Height, openOuterH,
          WA_MinWidth, 1,
          WA_MinHeight, 1,
          WA_MaxWidth, 0xffff,
          WA_MaxHeight, 0xffff,
          isTopLevelFramed ? WA_Zoom : TAG_IGNORE, reinterpret_cast<ULONG>(zoomBox),
          isTopLevelFramed ? WA_ExtraGadget_Iconify : TAG_IGNORE, TRUE,
          WA_Title, isPopup ? 0 : reinterpret_cast<ULONG>(window->mTitle.get()),
          WA_SkinInfo, static_cast<ULONG>(0),
          WA_UserPort, reinterpret_cast<ULONG>(window->mAppShell->GetMsgPort()),
          WA_IDCMP, kIDCMPFlags,
          WA_Flags, windowFlags,
          WA_ToolbarWindow, isPopup ? TRUE : FALSE,
          WA_HasAlpha, FALSE,
          WA_Activate, (!isPopup && window->mIsShown) ? TRUE : FALSE,
          TAG_DONE);
      }
    }

    if (!newWin) {
      // Keep mSuspendedForScreenClose set so a later reopen can retry.
      window->mScreen = nullptr;
      continue;
    }

    window->mSuspendedForScreenClose = false;
    window->mWindow = newWin;
    if (!window->mIsShown) {
      WindowAction(newWin, WAC_HIDEWINDOW, nullptr);
    }

    const int32_t oldW = window->mBounds.width;
    const int32_t oldH = window->mBounds.height;
    window->mBounds.SetRect(
      newWin->LeftEdge + newWin->BorderLeft,
      newWin->TopEdge + newWin->BorderTop,
      std::max<int32_t>(newWin->Width - newWin->BorderLeft -
                          newWin->BorderRight, 0),
      std::max<int32_t>(newWin->Height - newWin->BorderTop -
                          newWin->BorderBottom, 0));

    window->UpdateNativeSizeConstraints();
    const bool surfaceReady = window->PrepareNativeResize();
    if (window->mSuspendedTransparent) {
      window->SetTransparencyMode(eTransparencyTransparent);
    }
    window->RegisterAppWindow();
    window->ApplyNativeCursor(true);

    ResumedWindow item = {
      window,
      surfaceReady && (window->mBounds.width != oldW || window->mBounds.height != oldH),
      window->mBounds.width,
      window->mBounds.height,
      surfaceReady && window->mIsShown
    };
    resumed.AppendElement(item);
  }

  // Release the public screen lock before notifying Gecko, which may run JS
  // or spin a nested event loop.
  UnlockPubScreen(nullptr, screen);

  for (size_t i = 0; i < resumed.Length(); ++i) {
    RefPtr<nsWindow> window = resumed[i].window;
    if (window->mIsDestroyed) {
      continue;
    }
    if (resumed[i].resized) {
      window->NotifyWindowResized(resumed[i].width, resumed[i].height);
    }
    if (resumed[i].invalidate && !window->mIsDestroyed) {
      window->Invalidate(LayoutDeviceIntRect(0, 0, window->mBounds.width,
                                             window->mBounds.height));
    }
  }
}

void
nsWindow::OnDestroy()
{
  if (mOnDestroyCalled) {
    return;
  }

  mOnDestroyCalled = true;

  // Prevent deletion.
  nsCOMPtr<nsIWidget> kungFuDeathGrip = this;

  nsBaseWidget::OnDestroy();
  nsBaseWidget::Destroy();
  mParent = nullptr;

  NotifyWindowDestroyed();
}

void
nsWindow::SetTransparencyMode(nsTransparencyMode aMode)
{
  if (mIsDestroyed) {
    return;
  }
  if (!mWindow && mWindowType == eWindowType_child && mParent) {
    mParent->SetTransparencyMode(aMode);
    return;
  }
  // Only borderless native popups have a straight-alpha presentation buffer.
  // Do not change the opacity or activation policy of browser/dialog windows.
  if (!mWindow || mWindowType != eWindowType_popup) {
    return;
  }
  const bool transparent = aMode == eTransparencyTransparent;
  if (transparent == mIsTransparent) {
    return;
  }
  InvalidateNativeSnapshot();
  if (transparent) {
    // Screens/windows became BOOPSI objects in Intuition 51. Unsupported
    // screens and allocation failure must continue to report opaque.
    struct Library* intuition = OpenLibrary("intuition.library", 51);
    if (!intuition) {
      InvalidateNativeSnapshot();
      return;
    }
    ULONG support = SASA_SourceAlphaSupport_None;
    const bool supported = mScreen &&
      GetAttr(SA_SourceAlphaSupport, mScreen, &support) &&
      support != SASA_SourceAlphaSupport_None;
    CloseLibrary(intuition);
    if (!supported || !mSurface.IsValid() ||
        !mAlphaSurface.Allocate(mScreen, mSurface.Width(), mSurface.Height(),
                                nullptr, false)) {
      InvalidateNativeSnapshot();
      return;
    }
  }

  SetAttrs(mWindow, WA_HasAlpha, transparent ? TRUE : FALSE, TAG_DONE);
  ULONG actual = !transparent;
  if (!GetAttr(WA_HasAlpha, mWindow, &actual) || bool(actual) != transparent) {
    SetAttrs(mWindow, WA_HasAlpha, mIsTransparent ? TRUE : FALSE, TAG_DONE);
    if (!mIsTransparent) {
      mAlphaSurface.Free();
    }
    InvalidateNativeSnapshot();
    return;
  }
  mIsTransparent = transparent;
  if (!transparent) {
    mAlphaSurface.Free();
  }
  if (mLayerManager) {
    mLayerManager->Destroy();
    mLayerManager = nullptr;
  }
  InvalidateNativeSnapshot();
  Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
}

nsTransparencyMode
nsWindow::GetTransparencyMode()
{
  if (!mIsDestroyed && !mWindow && mWindowType == eWindowType_child && mParent) {
    return mParent->GetTransparencyMode();
  }
  return mIsTransparent ? eTransparencyTransparent : eTransparencyOpaque;
}

NS_IMETHODIMP
nsWindow::Show(bool aState)
{
  if (mMuiWindow && !mFullscreenBorderless) {
    if (aState && MorphOSMUI::IsIconified()) {
      MorphOSMUI::SetIconified(false);
    }
    if (aState == mIsShown) {
      if (aState && !mIsDestroyed && mBounds.width > 0 && mBounds.height > 0) {
        Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
      }
      return NS_OK;
    }
    mIsShown = aState;
    MorphOSMUI::SetWindowOpen(mMuiWindow, aState);
    if (aState && !mIsDestroyed && mBounds.width > 0 && mBounds.height > 0) {
      Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
    }
    return NS_OK;
  }

  bool uniconified = false;
  if (aState && mAppIcon) {
    RemoveAppIconResources();
    if (mSizeMode == nsSizeMode_Minimized) {
      mSizeMode = (mSizeModeBeforeMinimize == nsSizeMode_Maximized)
        ? nsSizeMode_Maximized : nsSizeMode_Normal;
      uniconified = true;
    }
  }

  if (aState == mIsShown) {
    /* Already in the requested state, but a Show(true) is also the point where
     * the front end expects the window to be presented: repaint it so a window
     * created natively visible is not left blank. */
    if (aState) {
      Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
    }
    if (uniconified && !mIsDestroyed && mWidgetListener) {
      mWidgetListener->SizeModeChanged(mSizeMode);
    }
    return NS_OK;
  }

  mIsShown = aState;

  if (!mWindow || mWindowType == eWindowType_invisible) {
    if (uniconified && !mIsDestroyed && mWidgetListener) {
      mWidgetListener->SizeModeChanged(mSizeMode);
    }
    return NS_OK;
  }

  if (mWindowType == eWindowType_popup) {
    MorphOSInputTrace("popup-show win=%p state=%d bounds=%dx%d+%d+%d",
                      (void*)mWindow, (int)aState, (int)mBounds.width,
                      (int)mBounds.height, (int)mBounds.x, (int)mBounds.y);
  }

  // The MorphOS Intuition has no ShowWindow/HideWindow; the hidable window
  // state is driven through WindowAction() (WAC_SHOWWINDOW/WAC_HIDEWINDOW).
  WindowAction(mWindow, aState ? WAC_SHOWWINDOW : WAC_HIDEWINDOW, nullptr);

  if (aState && mWindowType == eWindowType_popup) {
    /* A hidden popup keeps its place in the depth order, and Gecko reuses
     * popup widgets.  Once the toplevel has been brought to the front (its
     * depth gadget, a click-to-front commodity on a double-click) every
     * reused popup was shown behind it: invisible, with its clicks landing on
     * the toplevel.  A new window opens in front, which is why fresh popups
     * still drew.  WindowToFront() does not activate. */
    WindowToFront(mWindow);
  }

  if (aState) {
    Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
  }

  if (uniconified && !mIsDestroyed && mWidgetListener) {
    mWidgetListener->SizeModeChanged(mSizeMode);
  }

  return NS_OK;
}

nsIWidget*
nsWindow::GetParent()
{
  return mParent;
}

void
nsWindow::SetModal(bool aModal)
{
  mIsModal = aModal;
}

bool
nsWindow::IsVisible() const
{
  return mIsShown;
}

bool
nsWindow::IsFramedNonFullscreen() const
{
  return !mFullscreenBorderless &&
         mSizeMode != nsSizeMode_Fullscreen &&
         (mWindowType == eWindowType_toplevel ||
          mWindowType == eWindowType_dialog);
}

void
nsWindow::ClampFramedPosition(bool aAllowSlop, int32_t aWidth, int32_t aHeight,
                              int32_t* aX, int32_t* aY) const
{
  if (!aX || !aY || !mScreen || !IsFramedNonFullscreen()) {
    return;
  }

  int32_t borderL = mWindow ? mWindow->BorderLeft : 0;
  int32_t borderT = mWindow ? mWindow->BorderTop : 0;
  int32_t borderR = mWindow ? mWindow->BorderRight : 0;
  int32_t borderB = mWindow ? mWindow->BorderBottom : 0;
  if (mWindow && mMuiWindow && !mFullscreenBorderless) {
    borderL = mAreaLeft;
    borderT = mAreaTop;
    const int32_t frameW = std::max<int32_t>(
      mWindow->Width - mAreaWidth, mWindow->BorderLeft + mWindow->BorderRight);
    const int32_t frameH = std::max<int32_t>(
      mWindow->Height - mAreaHeight, mWindow->BorderTop + mWindow->BorderBottom);
    borderR = std::max<int32_t>(0, frameW - borderL);
    borderB = std::max<int32_t>(0, frameH - borderT);
  }
  const int32_t barH = ScreenTitlebarHeight(mScreen);
  const int32_t screenW = mScreen->Width;
  const int32_t screenH = mScreen->Height;
  const int32_t clientW = std::max<int32_t>(aWidth, 1);
  const int32_t clientH = std::max<int32_t>(aHeight, 1);

  const int32_t minX = borderL;
  const int32_t minY = barH + borderT;
  if (aAllowSlop) {
    const int32_t kSlop = 100;
    const int32_t slopMinX = borderL - clientW + kSlop;
    const int32_t slopMaxX = std::max<int32_t>(slopMinX, screenW - kSlop);
    const int32_t slopMaxY = std::max<int32_t>(minY, screenH - kSlop);
    *aX = std::max<int32_t>(slopMinX, std::min<int32_t>(*aX, slopMaxX));
    *aY = std::max<int32_t>(minY, std::min<int32_t>(*aY, slopMaxY));
  } else {
    const int32_t maxX = std::max<int32_t>(minX, screenW - clientW - borderR);
    const int32_t maxY = std::max<int32_t>(minY, screenH - clientH - borderB);
    *aX = std::max<int32_t>(minX, std::min<int32_t>(*aX, maxX));
    *aY = std::max<int32_t>(minY, std::min<int32_t>(*aY, maxY));
  }
}

void
nsWindow::ConstrainPosition(bool aAllowSlop, int32_t* aX, int32_t* aY)
{
  ClampFramedPosition(aAllowSlop, mBounds.width, mBounds.height, aX, aY);
}

NS_IMETHODIMP
nsWindow::Move(double aX, double aY)
{
  int32_t x = NSToIntRound(aX);
  int32_t y = NSToIntRound(aY);
  if (IsFramedNonFullscreen()) {
    ClampFramedPosition(false, mBounds.width, mBounds.height, &x, &y);
  }

  if (x == mBounds.x && y == mBounds.y) {
    return NS_OK;
  }

  LayoutDeviceIntPoint current = WidgetToScreenOffset();
  mBounds.x = x;
  mBounds.y = y;

  if (mWindow) {
    if (mMuiWindow && !mFullscreenBorderless) {
      const int32_t frameW = std::max<int32_t>(
        mWindow->Width - mAreaWidth,
        mWindow->BorderLeft + mWindow->BorderRight);
      const int32_t frameH = std::max<int32_t>(
        mWindow->Height - mAreaHeight,
        mWindow->BorderTop + mWindow->BorderBottom);
      ChangeWindowBox(mWindow, x - mAreaLeft, y - mAreaTop,
                      std::max<int32_t>(mBounds.width, 1) + frameW,
                      std::max<int32_t>(mBounds.height, 1) + frameH);
    } else {
      const int32_t outerW =
        mBounds.width + mWindow->BorderLeft + mWindow->BorderRight;
      const int32_t outerH =
        mBounds.height + mWindow->BorderTop + mWindow->BorderBottom;
      if (IsFramedNonFullscreen() && outerW > 0 && outerH > 0) {
        // Atomic box update avoids stale-size clamping when Move follows an
        // asynchronous SizeWindow (e.g. XUL dialog SizeShellTo + Center).
        ChangeWindowBox(mWindow, x - mWindow->BorderLeft, y - mWindow->BorderTop,
                        outerW, outerH);
      } else {
        MoveWindow(mWindow, x - current.x, y - current.y);
      }
    }
  }

  if (mWindowType == eWindowType_toplevel && mSizeMode == nsSizeMode_Normal &&
      !mHasFullscreenGeometry && !mAppIcon && !mMuiIconified) {
    mNormalBounds = mBounds;
    mHasNormalBounds = true;
  }

  return NS_OK;
}

NS_IMETHODIMP
nsWindow::Resize(double aWidth, double aHeight, bool aRepaint)
{
  return Resize(double(mBounds.x), double(mBounds.y), aWidth, aHeight, aRepaint);
}

NS_IMETHODIMP
nsWindow::Resize(double aX, double aY, double aWidth, double aHeight,
                 bool aRepaint)
{
  int32_t width = NSToIntRound(aWidth);
  int32_t height = NSToIntRound(aHeight);
  ConstrainSize(&width, &height);

  int32_t x = NSToIntRound(aX);
  int32_t y = NSToIntRound(aY);
  if (IsFramedNonFullscreen() && (x != mBounds.x || y != mBounds.y)) {
    ClampFramedPosition(false, width, height, &x, &y);
  }

  int32_t oldWidth = mBounds.width;
  int32_t oldHeight = mBounds.height;
  bool sizeChanged = (width != oldWidth || height != oldHeight);
  bool posChanged = (x != mBounds.x || y != mBounds.y);

  LayoutDeviceIntPoint current = WidgetToScreenOffset();

  // Build the buffer for the requested size before the old one is released or
  // the window is touched: a full-screen client needs two ~14 MB buffers
  // against the largest free block this machine has ever reported (16.7 MB),
  // and a failed allocation must leave the live surface and the native window
  // as they were.  The caller gets the failure; ReallocateSurface() below only
  // adopts the new buffer.
  WindowSurfaceMorphOS prepared;
  const bool preparedValid = sizeChanged && width > 0 && height > 0 && mScreen;
  if (preparedValid) {
    mSurface.TrimGpuCache();
  }
  if (preparedValid && !prepared.Allocate(mScreen, width, height, GpuOwner(),
                                          AllowVramSurface())) {
    MorphOSTrace("resize: surface alloc failed %dx%d keep %dx%d largest=%lu",
                 (int)width, (int)height, (int)mSurface.Width(),
                 (int)mSurface.Height(), (unsigned long)AvailMem(MEMF_LARGEST));
    return NS_ERROR_OUT_OF_MEMORY;
  }

  mBounds.SetRect(x, y, width, height);

  if (mWindow) {
    if (mMuiWindow && !mFullscreenBorderless) {
      const int32_t frameW = std::max<int32_t>(
        mWindow->Width - mAreaWidth,
        mWindow->BorderLeft + mWindow->BorderRight);
      const int32_t frameH = std::max<int32_t>(
        mWindow->Height - mAreaHeight,
        mWindow->BorderTop + mWindow->BorderBottom);
      ChangeWindowBox(mWindow, x - mAreaLeft, y - mAreaTop,
                      std::max<int32_t>(width, 1) + frameW,
                      std::max<int32_t>(height, 1) + frameH);
    } else {
      const int32_t outerW =
        std::max<int32_t>(width, 1) + mWindow->BorderLeft + mWindow->BorderRight;
      const int32_t outerH =
        std::max<int32_t>(height, 1) + mWindow->BorderTop + mWindow->BorderBottom;
      if ((posChanged && sizeChanged) ||
          (IsFramedNonFullscreen() && (posChanged || sizeChanged))) {
        ChangeWindowBox(mWindow, x - mWindow->BorderLeft, y - mWindow->BorderTop,
                        outerW, outerH);
      } else if (posChanged) {
        MoveWindow(mWindow, x - current.x, y - current.y);
      } else if (sizeChanged) {
        SizeWindow(mWindow, width - oldWidth, height - oldHeight);
      }
    }
  } else if (mMuiArea && !mFullscreenBorderless && sizeChanged &&
             width > 0 && height > 0) {
    SizeConstraints constraints = GetSizeConstraints();
    const int32_t minW = constraints.mMinSize.width > 0
      ? std::min<int32_t>(constraints.mMinSize.width, width)
      : std::min<int32_t>(160, width);
    const int32_t minH = constraints.mMinSize.height > 0
      ? std::min<int32_t>(constraints.mMinSize.height, height)
      : std::min<int32_t>(120, height);
    MorphOSMUI::SetAreaConstraints(mMuiArea, minW, minH, width, height);
  }

  if (mWindowType == eWindowType_popup) {
    MorphOSInputTrace("popup-resize win=%p %dx%d+%d+%d (size=%d pos=%d)",
                      (void*)mWindow, (int)width, (int)height, (int)x, (int)y,
                      (int)sizeChanged, (int)posChanged);
  }

  if (mWindowType == eWindowType_toplevel && mSizeMode == nsSizeMode_Normal &&
      !mHasFullscreenGeometry && !mAppIcon && !mMuiIconified) {
    mNormalBounds = mBounds;
    mHasNormalBounds = true;
  }

  if (sizeChanged) {
    CancelDeferredResize();
    // Adoption releases the old buffer; that is the only point where the
    // window and the surface disagree, and it no longer spans the native calls.
    ReallocateSurface(preparedValid ? &prepared : nullptr);
    mDirtyRegion.SetEmpty();
  }

  if (sizeChanged || posChanged) {
    NotifyWindowResized(width, height);
  }

  if (!mIsDestroyed && aRepaint) {
    Invalidate(LayoutDeviceIntRect(0, 0, width, height));
  }

  return NS_OK;
}

void
nsWindow::SetSizeMode(nsSizeMode aMode)
{
  if (mIsDestroyed || (!mWindow && !mMuiWindow) ||
      mWindowType == eWindowType_popup ||
      mWindowType == eWindowType_invisible) {
    nsBaseWidget::SetSizeMode(aMode);
    return;
  }
  if (mHasFullscreenGeometry || mSizeMode == nsSizeMode_Fullscreen) {
    return;
  }

  if (aMode == nsSizeMode_Minimized) {
    if (mMuiWindow) {
      if (mSizeMode == nsSizeMode_Minimized && MorphOSMUI::IsIconified()) {
        return;
      }
      IconifyWindow();
      if (MorphOSMUI::IsIconified()) {
        nsBaseWidget::SetSizeMode(nsSizeMode_Minimized);
      }
      return;
    }
    if (!mAppIcon) {
      IconifyWindow();
    }
    if (mAppIcon) {
      nsBaseWidget::SetSizeMode(nsSizeMode_Minimized);
    }
    return;
  }

  // Restore from iconify before applying Normal or Maximized.
  if (mMuiWindow && (mMuiIconified || MorphOSMUI::IsIconified())) {
    UniconifyWindow();
    if (mIsDestroyed || !mWindow) {
      return;
    }
  } else if (mAppIcon) {
    UniconifyWindow();
    if (mIsDestroyed || !mWindow) {
      return;
    }
  }

  if (!mWindow || !mScreen) {
    nsBaseWidget::SetSizeMode(aMode);
    return;
  }

  if (aMode == nsSizeMode_Maximized) {
    if (mSizeMode == nsSizeMode_Maximized) {
      return;
    }
    mNormalBounds = GetScreenBounds();
    mHasNormalBounds = true;

    const int32_t barH = ScreenTitlebarHeight(mScreen);
    const LayoutDeviceIntPoint offset = ClientOffset();
    const int32_t frameW = (mMuiWindow && !mFullscreenBorderless)
      ? std::max<int32_t>(mWindow->Width - mAreaWidth,
                          mWindow->BorderLeft + mWindow->BorderRight)
      : (mWindow->BorderLeft + mWindow->BorderRight);
    const int32_t frameH = (mMuiWindow && !mFullscreenBorderless)
      ? std::max<int32_t>(mWindow->Height - mAreaHeight,
                          mWindow->BorderTop + mWindow->BorderBottom)
      : (mWindow->BorderTop + mWindow->BorderBottom);
    const int32_t left = offset.x;
    const int32_t top = barH + offset.y;
    const int32_t width = std::max<int32_t>(mScreen->Width - frameW, 1);
    const int32_t height = std::max<int32_t>(mScreen->Height - barH - frameH, 1);

    nsBaseWidget::SetSizeMode(nsSizeMode_Maximized);
    mPendingMaximize = false;
    if (NS_FAILED(Resize(left, top, width, height, true))) {
      nsBaseWidget::SetSizeMode(nsSizeMode_Normal);
      return;
    }
    if (!mIsDestroyed && mWindow && mScreen) {
      const int32_t workH = std::max<int32_t>(mScreen->Height - barH, 1);
      const bool targetAtWorkArea =
        (mBounds.width + frameW >= mScreen->Width) &&
        (mBounds.height + frameH >= workH);
      const bool nativeAtWorkArea =
        mWindow->LeftEdge <= 0 && mWindow->TopEdge <= barH &&
        mWindow->Width >= mScreen->Width && mWindow->Height >= workH;
      if (targetAtWorkArea && !nativeAtWorkArea) {
        mPendingMaximize = true;
      }
    }
    return;
  }

  mPendingMaximize = false;
  const bool wasMaximized = (mSizeMode == nsSizeMode_Maximized);
  nsBaseWidget::SetSizeMode(nsSizeMode_Normal);
  if (wasMaximized && mHasNormalBounds &&
      mNormalBounds.width > 0 && mNormalBounds.height > 0) {
    Resize(mNormalBounds.x, mNormalBounds.y,
           mNormalBounds.width, mNormalBounds.height, true);
  }
}

nsresult
nsWindow::GetRestoredBounds(LayoutDeviceIntRect& aRect)
{
  if (mSizeMode == nsSizeMode_Normal || !mHasNormalBounds) {
    aRect = GetScreenBounds();
    return NS_OK;
  }
  aRect = mNormalBounds;
  return NS_OK;
}

void
nsWindow::UpdateSizeModeFromNative()
{
  if (mIsDestroyed || !mWindow || !mScreen ||
      mWindowType != eWindowType_toplevel || mHasFullscreenGeometry ||
      mSizeMode == nsSizeMode_Fullscreen || mSizeMode == nsSizeMode_Minimized ||
      mAppIcon || mMuiIconified) {
    return;
  }

  const int32_t barH = ScreenTitlebarHeight(mScreen);
  const int32_t workH = std::max<int32_t>(mScreen->Height - barH, 1);
  const bool atWorkArea =
    mWindow->LeftEdge <= 0 &&
    mWindow->TopEdge <= barH &&
    mWindow->Width >= mScreen->Width &&
    mWindow->Height >= workH;
  const bool isMaximized =
    atWorkArea ||
    ((mWindow->Flags & WFLG_ZOOMED) != 0 &&
     mWindow->Width >= mScreen->Width - 4 &&
     mWindow->Height >= workH - 4);

  if (mPendingMaximize) {
    if (!isMaximized) {
      // Wait for ChangeWindowBox from SetSizeMode(Maximized) to land.
      return;
    }
    mPendingMaximize = false;
  }

  const nsSizeMode newMode =
    isMaximized ? nsSizeMode_Maximized : nsSizeMode_Normal;
  if (newMode != mSizeMode) {
    mSizeMode = newMode;
    if (mWidgetListener) {
      mWidgetListener->SizeModeChanged(mSizeMode);
    }
  }
}

void
nsWindow::RemoveAppIconResources()
{
  if (mAppIcon) {
    if (WorkbenchBase) {
      RemoveAppIcon(mAppIcon);
    }
    mAppIcon = nullptr;
  }
  if (mAppIconDiskObj) {
    if (IconBase) {
      FreeDiskObject(mAppIconDiskObj);
    }
    mAppIconDiskObj = nullptr;
  }
  mAppIconLabel.Truncate();
}

void
nsWindow::IconifyWindow()
{
  if (mMuiWindow) {
    if (mIsDestroyed || mFullscreenBorderless || mHasFullscreenGeometry ||
        mSizeMode == nsSizeMode_Fullscreen ||
        mWindowType != eWindowType_toplevel) {
      return;
    }
    if (!MorphOSMUI::IsIconified()) {
      MorphOSMUI::SetIconified(true);
    }
    return;
  }

  if (mIsDestroyed || !mWindow || mAppIcon || mFullscreenBorderless ||
      mHasFullscreenGeometry || mSizeMode == nsSizeMode_Fullscreen ||
      mWindowType != eWindowType_toplevel || !WorkbenchBase || !IconBase ||
      !mAppShell || !mAppShell->GetWorkbenchPort()) {
    return;
  }

  struct DiskObject* diskObj =
    GetDiskObject(const_cast<STRPTR>("PROGDIR:BlueFox"));
  if (!diskObj) {
    diskObj = GetDefDiskObject(WBTOOL);
  }
  if (!diskObj) {
    return;
  }

  diskObj->do_Type = 0;
  diskObj->do_CurrentX = NO_ICON_POSITION;
  diskObj->do_CurrentY = NO_ICON_POSITION;

  if (mTitle.IsEmpty()) {
    mAppIconLabel.AssignLiteral("BlueFox");
  } else {
    mAppIconLabel = mTitle;
  }
  mAppIcon = AddAppIconA(
    0, reinterpret_cast<ULONG>(this),
    reinterpret_cast<UBYTE*>(const_cast<char*>(mAppIconLabel.get())),
    mAppShell->GetWorkbenchPort(), 0, diskObj, nullptr);
  if (!mAppIcon) {
    FreeDiskObject(diskObj);
    mAppIconLabel.Truncate();
    return;
  }
  mAppIconDiskObj = diskObj;

  if (mSizeMode != nsSizeMode_Minimized) {
    mSizeModeBeforeMinimize = mSizeMode;
  }
  mSizeMode = nsSizeMode_Minimized;
  UpdateMouseInside(false, mLastMousePoint);
  CheckForRollup(LayoutDeviceIntPoint(0, 0), true);
  Show(false);
  if (!mIsDestroyed && mWidgetListener) {
    mWidgetListener->SizeModeChanged(nsSizeMode_Minimized);
  }
}

void
nsWindow::UniconifyWindow()
{
  if (mMuiWindow) {
    if (!mIsDestroyed && MorphOSMUI::IsIconified()) {
      MorphOSMUI::SetIconified(false);
    }
    return;
  }

  if (mIsDestroyed) {
    RemoveAppIconResources();
    return;
  }
  if (!mAppIcon) {
    return;
  }

  RemoveAppIconResources();
  mSizeMode = (mSizeModeBeforeMinimize == nsSizeMode_Maximized)
    ? nsSizeMode_Maximized : nsSizeMode_Normal;
  Show(true);
  if (mWindow) {
    WindowToFront(mWindow);
    ActivateWindow(mWindow);
  }
  if (!mIsDestroyed && mWidgetListener) {
    mWidgetListener->SizeModeChanged(mSizeMode);
  }
}

void
nsWindow::OnAppIconActivated(const nsTArray<nsCString>& aPaths)
{
  RefPtr<nsWindow> kungFuDeathGrip(this);
  UniconifyWindow();
  if (!mIsDestroyed && !aPaths.IsEmpty()) {
    LayoutDeviceIntPoint offset = ClientOffset();
    HandleAmbientDrop(offset.x + mBounds.width / 2,
                      offset.y + mBounds.height / 2, aPaths);
  }
}

void
nsWindow::RegisterAppWindow()
{
  if (mIsDestroyed || !mWindow || mAppWindow ||
      mWindowType != eWindowType_toplevel || !WorkbenchBase ||
      !mAppShell || !mAppShell->GetWorkbenchPort()) {
    return;
  }
  mAppWindow = AddAppWindowA(0, reinterpret_cast<ULONG>(this), mWindow,
                             mAppShell->GetWorkbenchPort(), nullptr);
}

void
nsWindow::UnregisterAppWindow()
{
  if (mAppWindow) {
    if (WorkbenchBase) {
      RemoveAppWindow(mAppWindow);
    }
    mAppWindow = nullptr;
  }
}

void
nsWindow::HandleAmbientDrop(int32_t aWindowX, int32_t aWindowY,
                            const nsTArray<nsCString>& aPaths)
{
  if (mIsDestroyed || !mEnabled || !mWindow || aPaths.IsEmpty()) {
    return;
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);

  nsCOMPtr<nsIDragService> service =
    do_GetService("@mozilla.org/widget/dragservice;1");
  nsDragServiceMorphOS* dragService = nsDragServiceMorphOS::GetInstance();
  if (!service || !dragService || !dragService->BeginExternalFileDrop(aPaths)) {
    return;
  }

  LayoutDeviceIntPoint offset = ClientOffset();
  LayoutDeviceIntPoint point(aWindowX - offset.x, aWindowY - offset.y);
  point.x = std::max<int32_t>(
    0, std::min<int32_t>(point.x, std::max<int32_t>(mBounds.width - 1, 0)));
  point.y = std::max<int32_t>(
    0, std::min<int32_t>(point.y, std::max<int32_t>(mBounds.height - 1, 0)));

  auto dispatchDrag = [&](EventMessage aMsg) {
    WidgetDragEvent event(true, aMsg, this);
    event.mRefPoint = point;
    event.inputSource = nsIDOMMouseEvent::MOZ_SOURCE_MOUSE;
    nsEventStatus status = nsEventStatus_eIgnore;
    DispatchEvent(&event, status);
  };

  dispatchDrag(eDragEnter);

  if (!mIsDestroyed) {
    dragService->SetDragAction(nsIDragService::DRAGDROP_ACTION_COPY);
    dragService->SetCanDrop(false);
    dispatchDrag(eDragOver);
  }

  bool canDrop = false;
  dragService->GetCanDrop(&canDrop);
  if (!mIsDestroyed && canDrop) {
    dragService->SetDragEndPoint(point + WidgetToScreenOffset());
    dispatchDrag(eDrop);
  }

  if (!mIsDestroyed) {
    dispatchDrag(eDragExit);
  }

  dragService->EndDragSession(true);
}

nsresult
nsWindow::MakeFullScreen(bool aFullScreen, nsIScreen* aScreen)
{
  if (mIsDestroyed || !mWindow || !mWidgetListener) {
    return NS_ERROR_NOT_AVAILABLE;
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);
  if (aFullScreen != mHasFullscreenGeometry) {
    if (aFullScreen) {
      mSizeModeBeforeFullscreen = mSizeMode;
    }
    // Resize can reenter; ordinary size-mode changes do not undo our geometry.
    mHasFullscreenGeometry = aFullScreen;
    nsBaseWidget::SetSizeMode(aFullScreen ? nsSizeMode_Fullscreen
                                        : mSizeModeBeforeFullscreen);
    Unused << aScreen;
    if (!ApplyFullscreenGeometry(aFullScreen)) {
      // The new geometry has no back buffer.  Nothing was torn down, so the
      // window still shows the previous geometry and the widget state must not
      // claim the change either - otherwise the next toggle compares equal and
      // does nothing, for good.  FullscreenChanged() is deliberately not
      // called: nsGlobalWindow::FinishFullscreenChange() takes its mismatch
      // branch for aIsFullscreen=true, asserts, and never thaws the refresh
      // driver, freezing the browser.  Returning the error makes
      // nsGlobalWindow::SetFullscreenInternal call FinishFullscreenChange()
      // itself, which thaws.
      mHasFullscreenGeometry = !aFullScreen;
      nsBaseWidget::SetSizeMode(aFullScreen ? mSizeModeBeforeFullscreen
                                            : nsSizeMode_Fullscreen);
      MorphOSTrace("fullscreen: fs=%d reverted, no back buffer", (int)aFullScreen);
      return NS_ERROR_OUT_OF_MEMORY;
    }
  }

  // Unlike GTK, Intuition sends no fullscreen-state event. NS_OK promises
  // this callback: it completes DOM fullscreen and thaws the refresh driver.
  // Keep the existing base geometry path and do not synthesize SizeModeChanged,
  // which calls SetFullScreen back through the chrome window listener.
  if (mIsDestroyed || !mWidgetListener) {
    return NS_ERROR_NOT_AVAILABLE;
  }
  mWidgetListener->FullscreenChanged(aFullScreen);
  return NS_OK;
}

bool
nsWindow::SwapFullscreenWindow(struct Window* aNewWin, bool aFullScreen,
                               int32_t* aRequestedWidth,
                               int32_t* aRequestedHeight)
{
  if (!aNewWin) {
    return false;
  }

  const int32_t newW = std::max<int32_t>(
    aNewWin->Width - aNewWin->BorderLeft - aNewWin->BorderRight, 0);
  const int32_t newH = std::max<int32_t>(
    aNewWin->Height - aNewWin->BorderTop - aNewWin->BorderBottom, 0);
  if (aRequestedWidth) {
    *aRequestedWidth = newW;
  }
  if (aRequestedHeight) {
    *aRequestedHeight = newH;
  }
  if (newW <= 0 || newH <= 0) {
    CloseNativeWindow(aNewWin);
    return false;
  }

  const LayoutDeviceIntRect newBounds(
    aNewWin->LeftEdge + aNewWin->BorderLeft,
    aNewWin->TopEdge + aNewWin->BorderTop,
    newW, newH);

  // Allocate the replacement surface before detaching the overlay or swapping
  // mWindow so OOM leaves the live window and overlay untouched.
  WindowSurfaceMorphOS prepared;
  const bool needAlloc = !mSurface.IsValid() ||
    mSurface.Width() != newW || mSurface.Height() != newH;
  if (needAlloc) {
    mSurface.TrimGpuCache();
  }
  if (needAlloc && !prepared.Allocate(mScreen, newW, newH, GpuOwner(),
                                      AllowVramSurface())) {
    MorphOSTrace("fullscreen: surface alloc failed %dx%d keep %dx%d largest=%lu",
                 (int)newW, (int)newH, (int)mSurface.Width(),
                 (int)mSurface.Height(), (unsigned long)AvailMem(MEMF_LARGEST));
    CloseNativeWindow(aNewWin);
    return false;
  }

  struct Window* oldWin = mWindow;
  const LayoutDeviceIntRect oldBounds = mBounds;

  // Detach and delete the VLayer handle while oldWin is still open.
  OverlayDetach(true);

  UnregisterWindow();
  mWindow = aNewWin;
  RegisterWindow();

  mBounds = newBounds;
  const bool surfOk = ReallocateSurface(needAlloc ? &prepared : nullptr);
  if (!surfOk || !mSurface.IsValid() ||
      mSurface.Width() != newW || mSurface.Height() != newH) {
    UnregisterWindow();
    mWindow = oldWin;
    RegisterWindow();
    CloseNativeWindow(aNewWin);
    mBounds = oldBounds;
    ReallocateSurface();
    return false;
  }

  mFullscreenBorderless = aFullScreen;
  InvalidateNativeSnapshot();
  mDirtyRegion.SetEmpty();
  UpdateNativeSizeConstraints();
  ApplyNativeCursor(true);
  if (mIsShown) {
    WindowToFront(mWindow);
    ActivateWindow(mWindow);
  } else {
    WindowAction(mWindow, WAC_HIDEWINDOW, nullptr);
  }
  UnregisterAppWindow();
  CloseNativeWindow(oldWin);
  RegisterAppWindow();

  if (mWidgetListener &&
      (oldBounds.x != mBounds.x || oldBounds.y != mBounds.y)) {
    mWidgetListener->WindowMoved(this, mBounds.x, mBounds.y);
  }
  if (!mIsDestroyed) {
    NotifyWindowResized(mBounds.width, mBounds.height);
  }
  if (!mIsDestroyed) {
    Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
  }
  return true;
}

bool
nsWindow::ApplyMUIFullscreenGeometry(bool aFullScreen,
                                     int32_t* aRequestedWidth,
                                     int32_t* aRequestedHeight)
{
  if (!mMuiWindow || !mScreen || !mAppShell || !mAppShell->GetMsgPort()) {
    return false;
  }

  if (aFullScreen) {
    if (!mIsShown || !mWindow) {
      return false;
    }

    // Open the borderless Intuition window on mScreen FIRST so a dedicated
    // MUI public screen keeps visitor count >= 1 across the transition.
    const ULONG fsFlags =
      WFLG_BORDERLESS | WFLG_SIMPLE_REFRESH | WFLG_REPORTMOUSE | WFLG_RMBTRAP;
    struct Window* newWin = OpenWindowTags(
      nullptr,
      WA_PubScreen, reinterpret_cast<ULONG>(mScreen),
      WA_Left, 0,
      WA_Top, 0,
      WA_Width, mScreen->Width,
      WA_Height, mScreen->Height,
      WA_MinWidth, 1,
      WA_MinHeight, 1,
      WA_MaxWidth, 0xffff,
      WA_MaxHeight, 0xffff,
      WA_Title, static_cast<ULONG>(0),
      WA_SkinInfo, static_cast<ULONG>(0),
      WA_UserPort, reinterpret_cast<ULONG>(mAppShell->GetMsgPort()),
      WA_IDCMP, kIDCMPFlags,
      WA_Flags, fsFlags,
      WA_HasAlpha, FALSE,
      WA_Activate, FALSE,
      TAG_DONE);
    if (!newWin) {
      return false;
    }

    const int32_t newW = std::max<int32_t>(
      newWin->Width - newWin->BorderLeft - newWin->BorderRight, 0);
    const int32_t newH = std::max<int32_t>(
      newWin->Height - newWin->BorderTop - newWin->BorderBottom, 0);
    if (aRequestedWidth) {
      *aRequestedWidth = newW;
    }
    if (aRequestedHeight) {
      *aRequestedHeight = newH;
    }
    if (newW <= 0 || newH <= 0) {
      CloseNativeWindow(newWin);
      return false;
    }

    WindowSurfaceMorphOS prepared;
    const bool needAlloc = !mSurface.IsValid() ||
      mSurface.Width() != newW || mSurface.Height() != newH;
    if (needAlloc) {
      mSurface.TrimGpuCache();
    }
    if (needAlloc && !prepared.Allocate(mScreen, newW, newH, GpuOwner(),
                                        AllowVramSurface())) {
      CloseNativeWindow(newWin);
      return false;
    }

    const LayoutDeviceIntRect oldBounds = mBounds;
    CancelDeferredResize();
    OverlayDetach(true);

    // Mark borderless fullscreen BEFORE closing mMuiWindow so OnMUIHide()
    // and OnMUICleanup() leave our live fullscreen window and surface untouched.
    mFullscreenBorderless = true;
    mWindow = newWin;
    mBounds.SetRect(newWin->LeftEdge + newWin->BorderLeft,
                    newWin->TopEdge + newWin->BorderTop,
                    newW, newH);
    const bool surfOk = ReallocateSurface(needAlloc ? &prepared : nullptr);
    if (!surfOk || !mSurface.IsValid() ||
        mSurface.Width() != newW || mSurface.Height() != newH) {
      mFullscreenBorderless = false;
      mWindow = MorphOSMUI::GetIntuitionWindow(mMuiWindow);
      CloseNativeWindow(newWin);
      mBounds = oldBounds;
      ReallocateSurface();
      return false;
    }

    MorphOSMUI::SetWindowOpen(mMuiWindow, false);

    InvalidateNativeSnapshot();
    mDirtyRegion.SetEmpty();
    mHasPendingBlit = false;
    mPendingBlitRegion.SetEmpty();
    UpdateNativeSizeConstraints();
    ApplyNativeCursor(true);
    WindowToFront(mWindow);
    ActivateWindow(mWindow);

    if (mWidgetListener &&
        (oldBounds.x != mBounds.x || oldBounds.y != mBounds.y)) {
      mWidgetListener->WindowMoved(this, mBounds.x, mBounds.y);
    }
    if (!mIsDestroyed) {
      NotifyWindowResized(mBounds.width, mBounds.height);
    }
    if (!mIsDestroyed) {
      Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
    }
    return true;
  }

  // Exiting fullscreen: open mMuiWindow FIRST while mFullscreenBorderless is
  // still true (keeping the screen visitor count >= 1 and preventing OnMUIShow
  // from racing with the swap), then swap back and close the borderless window.
  if (!mFullscreenBorderless || !mWindow) {
    return false;
  }

  struct Window* borderlessWin = mWindow;
  struct Screen* oldScreen = mScreen;
  const LayoutDeviceIntRect oldBounds = mBounds;

  MorphOSMUI::SetWindowOpen(mMuiWindow, true);
  struct Window* muiNativeWin = MorphOSMUI::GetIntuitionWindow(mMuiWindow);
  if (!muiNativeWin) {
    MorphOSMUI::SetWindowOpen(mMuiWindow, false);
    return false;
  }

  int32_t areaL = muiNativeWin->BorderLeft;
  int32_t areaT = muiNativeWin->BorderTop;
  int32_t areaW = std::max<int32_t>(
    muiNativeWin->Width - muiNativeWin->BorderLeft - muiNativeWin->BorderRight, 0);
  int32_t areaH = std::max<int32_t>(
    muiNativeWin->Height - muiNativeWin->BorderTop - muiNativeWin->BorderBottom, 0);
  MorphOSMUI::GetAreaRect(mMuiArea, &areaL, &areaT, &areaW, &areaH);
  areaW = std::max<int32_t>(areaW, 0);
  areaH = std::max<int32_t>(areaH, 0);

  if (aRequestedWidth) {
    *aRequestedWidth = areaW;
  }
  if (aRequestedHeight) {
    *aRequestedHeight = areaH;
  }
  if (areaW <= 0 || areaH <= 0) {
    MorphOSMUI::SetWindowOpen(mMuiWindow, false);
    return false;
  }

  struct Screen* muiScreen = muiNativeWin->WScreen ? muiNativeWin->WScreen : oldScreen;
  WindowSurfaceMorphOS prepared;
  const bool needAlloc = !mSurface.IsValid() ||
    mSurface.Width() != areaW || mSurface.Height() != areaH ||
    muiScreen != oldScreen;
  if (needAlloc) {
    mSurface.TrimGpuCache();
  }
  if (needAlloc && !prepared.Allocate(muiScreen, areaW, areaH, GpuOwner(),
                                      AllowVramSurface())) {
    MorphOSMUI::SetWindowOpen(mMuiWindow, false);
    return false;
  }

  CancelDeferredResize();
  OverlayDetach(true);

  mFullscreenBorderless = false;
  mWindow = muiNativeWin;
  mScreen = muiScreen;
  mAreaLeft = areaL;
  mAreaTop = areaT;
  mAreaWidth = areaW;
  mAreaHeight = areaH;
  mBounds.SetRect(mWindow->LeftEdge + mAreaLeft,
                  mWindow->TopEdge + mAreaTop,
                  mAreaWidth, mAreaHeight);
  const bool surfOk = ReallocateSurface(needAlloc ? &prepared : nullptr);
  if (!surfOk || !mSurface.IsValid() ||
      mSurface.Width() != areaW || mSurface.Height() != areaH) {
    mFullscreenBorderless = true;
    mWindow = borderlessWin;
    mScreen = oldScreen;
    mBounds = oldBounds;
    MorphOSMUI::SetWindowOpen(mMuiWindow, false);
    ReallocateSurface();
    return false;
  }

  CloseNativeWindow(borderlessWin);

  if (muiScreen && muiScreen != oldScreen) {
    nsScreenManagerMorphOS::RefreshScreens(muiScreen);
    mOverlayProbed = false;
    mOverlayUnavailable = false;
  }

  InvalidateNativeSnapshot();
  mDirtyRegion.SetEmpty();
  mHasPendingBlit = false;
  mPendingBlitRegion.SetEmpty();
  ApplyNativeCursor(true);
  if (mIsShown) {
    WindowToFront(mWindow);
    ActivateWindow(mWindow);
  } else {
    MorphOSMUI::SetWindowOpen(mMuiWindow, false);
  }

  if (mWidgetListener &&
      (oldBounds.x != mBounds.x || oldBounds.y != mBounds.y)) {
    mWidgetListener->WindowMoved(this, mBounds.x, mBounds.y);
  }
  if (!mIsDestroyed) {
    NotifyWindowResized(mBounds.width, mBounds.height);
  }
  if (!mIsDestroyed) {
    Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
  }
  return true;
}

// Desktop fullscreen on the screen the window already lives on: reopen a
// borderless Intuition window covering (0,0,Screen->Width,Screen->Height)
// so fullscreen playback is edge-to-edge without screen titlebar or borders,
// and reopen the framed window on exit.  Never a second screen: a same-mode
// CustomScreen would shear Workbench until the next mode change.  Falls back
// to the framed work-area resize if borderless OpenWindowTags fails.
bool
nsWindow::ApplyFullscreenGeometry(bool aFullScreen)
{
  nsresult rv = NS_OK;
  int32_t requestedWidth = mBounds.width;
  int32_t requestedHeight = mBounds.height;
  bool backBuffer = false;
  bool handledByReopen = false;

  const bool canReopenBase = mWindow && mScreen && mAppShell &&
    mAppShell->GetMsgPort() &&
    mWindowType != eWindowType_popup &&
    mWindowType != eWindowType_invisible;

  if (aFullScreen) {
    if (!mOriginalBounds) {
      mOriginalBounds = new LayoutDeviceIntRect();
    }
    if (mOriginalBounds) {
      *mOriginalBounds = GetScreenBounds();
    }
    if (mWindow) {
      mOriginalOuterX = mWindow->LeftEdge;
      mOriginalOuterY = mWindow->TopEdge;
    }
    mOriginalClientW = std::max<int32_t>(mBounds.width, 1);
    mOriginalClientH = std::max<int32_t>(mBounds.height, 1);

    if (mMuiWindow && canReopenBase && mIsShown) {
      handledByReopen = true;
      backBuffer = ApplyMUIFullscreenGeometry(true, &requestedWidth,
                                              &requestedHeight);
    } else if (canReopenBase && mIsShown) {
      const ULONG fsFlags =
        WFLG_BORDERLESS | WFLG_SIMPLE_REFRESH | WFLG_REPORTMOUSE | WFLG_RMBTRAP;
      struct Window* newWin = OpenWindowTags(
        nullptr,
        WA_PubScreen, reinterpret_cast<ULONG>(mScreen),
        WA_Left, 0,
        WA_Top, 0,
        WA_Width, mScreen->Width,
        WA_Height, mScreen->Height,
        WA_MinWidth, 1,
        WA_MinHeight, 1,
        WA_MaxWidth, 0xffff,
        WA_MaxHeight, 0xffff,
        WA_Title, static_cast<ULONG>(0),
        WA_SkinInfo, static_cast<ULONG>(0),
        WA_UserPort, reinterpret_cast<ULONG>(mAppShell->GetMsgPort()),
        WA_IDCMP, kIDCMPFlags,
        WA_Flags, fsFlags,
        WA_HasAlpha, FALSE,
        WA_Activate, FALSE,
        TAG_DONE);
      if (newWin) {
        handledByReopen = true;
        backBuffer = SwapFullscreenWindow(newWin, true,
                                          &requestedWidth, &requestedHeight);
      } else {
        MorphOSTrace("fullscreen: borderless OpenWindowTags failed, "
                     "falling back to framed resize");
      }
    }

    if (!handledByReopen) {
      int32_t bar = ScreenTitlebarHeight(mScreen);
      const LayoutDeviceIntPoint offset = ClientOffset();
      const int32_t frameW = (mMuiWindow && !mFullscreenBorderless)
        ? std::max<int32_t>(mWindow->Width - mAreaWidth,
                            mWindow->BorderLeft + mWindow->BorderRight)
        : (mWindow->BorderLeft + mWindow->BorderRight);
      const int32_t frameH = (mMuiWindow && !mFullscreenBorderless)
        ? std::max<int32_t>(mWindow->Height - mAreaHeight,
                            mWindow->BorderTop + mWindow->BorderBottom)
        : (mWindow->BorderTop + mWindow->BorderBottom);
      int32_t left = offset.x;
      int32_t top = bar + offset.y;
      int32_t width = std::max<int32_t>(mScreen->Width - frameW, 0);
      int32_t height = std::max<int32_t>(mScreen->Height - bar - frameH, 0);
      requestedWidth = width;
      requestedHeight = height;
      rv = Resize(left, top, width, height, true);
    }
  } else {
    if (mMuiWindow && canReopenBase && mFullscreenBorderless) {
      handledByReopen = true;
      backBuffer = ApplyMUIFullscreenGeometry(false, &requestedWidth,
                                              &requestedHeight);
    } else if (canReopenBase && mFullscreenBorderless &&
               mOriginalClientW > 0 && mOriginalClientH > 0) {
      const ULONG framedFlags =
        NativeFlagsForBorderStyle(mBorderStyle, mWindowType) & ~WFLG_ACTIVATE;
      const int32_t barH = ScreenTitlebarHeight(mScreen);
      const bool isTopLevelFramed =
        (mWindowType == eWindowType_toplevel && (framedFlags & WFLG_SIZEGADGET));
      WORD zoomBox[4] = {
        0,
        static_cast<WORD>(barH),
        static_cast<WORD>(mScreen->Width),
        static_cast<WORD>(std::max<int32_t>(mScreen->Height - barH, 1))
      };
      struct Window* newWin = OpenWindowTags(
        nullptr,
        WA_PubScreen, reinterpret_cast<ULONG>(mScreen),
        WA_Left, mOriginalOuterX,
        WA_Top, mOriginalOuterY,
        WA_InnerWidth, mOriginalClientW,
        WA_InnerHeight, mOriginalClientH,
        WA_MinWidth, 1,
        WA_MinHeight, 1,
        WA_MaxWidth, 0xffff,
        WA_MaxHeight, 0xffff,
        isTopLevelFramed ? WA_Zoom : TAG_IGNORE, reinterpret_cast<ULONG>(zoomBox),
        isTopLevelFramed ? WA_ExtraGadget_Iconify : TAG_IGNORE, TRUE,
        WA_Title, reinterpret_cast<ULONG>(mTitle.get()),
        WA_SkinInfo, static_cast<ULONG>(0),
        WA_UserPort, reinterpret_cast<ULONG>(mAppShell->GetMsgPort()),
        WA_IDCMP, kIDCMPFlags,
        WA_Flags, framedFlags,
        WA_HasAlpha, FALSE,
        WA_Activate, FALSE,
        TAG_DONE);
      if (newWin) {
        handledByReopen = true;
        backBuffer = SwapFullscreenWindow(newWin, false,
                                          &requestedWidth, &requestedHeight);
      } else {
        MorphOSTrace("fullscreen: framed restore OpenWindowTags failed, "
                     "falling back to resize");
      }
    }

    if (!handledByReopen && mOriginalBounds) {
      LayoutDeviceIntRect bounds = *mOriginalBounds;
      requestedWidth = bounds.width;
      requestedHeight = bounds.height;
      rv = Resize(bounds.x, bounds.y, bounds.width, bounds.height, true);
    }
  }

  if (!handledByReopen) {
    backBuffer = NS_SUCCEEDED(rv) && mSurface.IsValid() &&
      mSurface.Width() == requestedWidth &&
      mSurface.Height() == requestedHeight;
  }

  /* One line that separates the three explanations of "F11 -> black":
   *   surf=fail        the full-screen buffers could not be allocated.
   *   surf=ok, no next line   a native call did not return (the upload wedge).
   *   surf=ok, client!=req    Intuition did not grant the geometry.
   *
   * MoveWindow/SizeWindow only queue a request (intuition.library autodoc: the
   * window moves "the next time Intuition receives an input event"), so native=
   * read here is usually still the pre-transition size.  native is the outer
   * window size; client= is that minus the borders, i.e. what mBounds asks for.
   * defer=1 means the request was still pending when the line was written, not
   * that it was refused: only a later record with client != req after the
   * IDCMP_NEWSIZE arrival is a refusal.  req= is what this transition asked for;
   * defer=0 means it had already been applied when the line was written. */
  const long modeWidth = (mScreen && mScreen->RastPort.BitMap)
    ? (long)GetCyberMapAttr(mScreen->RastPort.BitMap, CYBRMATTR_WIDTH) : -1;
  const long modeHeight = (mScreen && mScreen->RastPort.BitMap)
    ? (long)GetCyberMapAttr(mScreen->RastPort.BitMap, CYBRMATTR_HEIGHT) : -1;
  const long modeDepth = (mScreen && mScreen->RastPort.BitMap)
    ? (long)GetCyberMapAttr(mScreen->RastPort.BitMap, CYBRMATTR_DEPTH) : -1;
  const int nativeWidth = mWindow ? (int)mWindow->Width : -1;
  const int nativeHeight = mWindow ? (int)mWindow->Height : -1;
  const int clientWidth = mWindow ? (int)std::max<int32_t>(
    mWindow->Width - mWindow->BorderLeft - mWindow->BorderRight, 0) : -1;
  const int clientHeight = mWindow ? (int)std::max<int32_t>(
    mWindow->Height - mWindow->BorderTop - mWindow->BorderBottom, 0) : -1;

  char fsLine[256];
  snprintf(fsLine, sizeof(fsLine),
           "fs=%d screen=%p mode=%ldx%ld@%ld win=%p req=%dx%d "
           "native=%dx%d client=%dx%d defer=%d surf=%s:%dx%d largest=%lu",
           (int)aFullScreen, (void*)mScreen, modeWidth, modeHeight,
           modeDepth, (void*)mWindow, (int)requestedWidth,
           (int)requestedHeight, nativeWidth, nativeHeight, clientWidth,
           clientHeight,
           (int)(clientWidth != requestedWidth ||
                 clientHeight != requestedHeight),
           backBuffer ? "ok" : "fail", (int)mSurface.Width(),
           (int)mSurface.Height(), (unsigned long)AvailMem(MEMF_LARGEST));
  MorphOSTrace("%s", fsLine);
  // stderr is freopened onto PROGDIR:pf.err; the trace ring dies with the
  // machine, and the case this line exists for is a hard wedge.
  fprintf(stderr, "%s\n", fsLine);
  fflush(stderr);
  return backBuffer;
}

void
nsWindow::SetSizeConstraints(const SizeConstraints& aConstraints)
{
  nsBaseWidget::SetSizeConstraints(aConstraints);
  if (mMuiArea && !mFullscreenBorderless) {
    const int32_t defW = std::max<int32_t>(mBounds.width, 1);
    const int32_t defH = std::max<int32_t>(mBounds.height, 1);
    const int32_t minW = aConstraints.mMinSize.width > 0
      ? std::min<int32_t>(aConstraints.mMinSize.width, defW)
      : std::min<int32_t>(160, defW);
    const int32_t minH = aConstraints.mMinSize.height > 0
      ? std::min<int32_t>(aConstraints.mMinSize.height, defH)
      : std::min<int32_t>(120, defH);
    MorphOSMUI::SetAreaConstraints(mMuiArea, minW, minH, defW, defH);
  }
  UpdateNativeSizeConstraints();
}

NS_IMETHODIMP
nsWindow::SetCursor(nsCursor aCursor)
{
  if (mIsDestroyed) {
    return NS_OK;
  }
  if (!mWindow && mWindowType == eWindowType_child && mParent) {
    mCursor = aCursor;
    return mParent->SetCursor(aCursor);
  }
  if (mCursor == aCursor && !mUpdateCursor) {
    return NS_OK;
  }
  mCursor = aCursor;
  mUpdateCursor = false;
  ApplyNativeCursor(false);
  return NS_OK;
}

void
nsWindow::ApplyNativeCursor(bool aForce)
{
  if (!mWindow || mIsDestroyed) {
    return;
  }
  const ULONG pointerType = NativePointerTypeForCursor(mCursor);
  if (!aForce && pointerType == mNativePointerType) {
    return;
  }
  SetWindowPointer(mWindow, WA_PointerType, pointerType, TAG_DONE);
  mNativePointerType = pointerType;
}

void
nsWindow::UpdateNativeSizeConstraints()
{
  if (!mWindow || (mMuiWindow && !mFullscreenBorderless)) {
    return;
  }

  SizeConstraints constraints = GetSizeConstraints();
  // WindowLimits rejects limits that exclude the current outer size.
  WindowLimits(mWindow,
    std::min<int32_t>(mWindow->Width,
      NativeSizeLimit(constraints.mMinSize.width)),
    std::min<int32_t>(mWindow->Height,
      NativeSizeLimit(constraints.mMinSize.height)),
    std::max<int32_t>(mWindow->Width,
      NativeSizeLimit(constraints.mMaxSize.width)),
    std::max<int32_t>(mWindow->Height,
      NativeSizeLimit(constraints.mMaxSize.height)));
}

NS_IMETHODIMP
nsWindow::Enable(bool aState)
{
  RefPtr<nsWindow> kungFuDeathGrip(this);
  mEnabled = aState;
  if (mMuiWindow && !mFullscreenBorderless) {
    MorphOSMUI::SetWindowSleep(mMuiWindow, !aState);
  }
  if (!aState) {
    mClickCount = 0;
    mPrev1DownCode = mPrev1DownQual = mPrev2DownCode = mPrev2DownQual = 0;
    UpdateMouseInside(false, mLastMousePoint);
  }
  return NS_OK;
}

bool
nsWindow::IsEnabled() const
{
  return mEnabled;
}

NS_IMETHODIMP
nsWindow::SetFocus(bool aRaise)
{
  if (aRaise && mEnabled && !mIsDestroyed &&
      mWindowType != eWindowType_invisible) {
    if (mMuiWindow && MorphOSMUI::IsIconified()) {
      MorphOSMUI::SetIconified(false);
    }
    if (mWindow) {
      if (mMuiWindow) {
        WindowToFront(mWindow);
      }
      ActivateWindow(mWindow);
    }
  }
  return NS_OK;
}

LayoutDeviceIntRect
nsWindow::GetBounds()
{
  // Client-area coordinates: the widget origin is the top left of the
  // content, as for the gtk backend.
  return LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height);
}

LayoutDeviceIntRect
nsWindow::GetClientBounds()
{
  return LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height);
}

LayoutDeviceIntRect
nsWindow::GetScreenBounds()
{
  return LayoutDeviceIntRect(WidgetToScreenOffset(),
                             LayoutDeviceIntSize(mBounds.width, mBounds.height));
}

LayoutDeviceIntPoint
nsWindow::WidgetToScreenOffset()
{
  if (mWindow) {
    // Client origin of the window (open question 4).
    return LayoutDeviceIntPoint(mBounds.x, mBounds.y);
  }

  if (mNativeParent) {
    return LayoutDeviceIntPoint(
      mNativeParent->LeftEdge + mNativeParent->BorderLeft + mBounds.x,
      mNativeParent->TopEdge + mNativeParent->BorderTop + mBounds.y);
  }

  if (mParent) {
    return mParent->WidgetToScreenOffset() + mBounds.TopLeft();
  }

  return LayoutDeviceIntPoint(mBounds.x, mBounds.y);
}

nsresult
nsWindow::ConfigureChildren(const nsTArray<Configuration>& aConfigurations)
{
  // M4 stores clip rectangles only.  The children are virtual (no native
  // windows), so there is nothing to move or resize natively.
  for (uint32_t i = 0; i < aConfigurations.Length(); ++i) {
    const Configuration& configuration = aConfigurations[i];
    if (configuration.mChild) {
      configuration.mChild->SetWindowClipRegion(configuration.mClipRegion,
                                               false);
    }
  }
  return NS_OK;
}

NS_IMETHODIMP
nsWindow::Invalidate(const LayoutDeviceIntRect& aRect)
{
  if (mIsDestroyed || aRect.IsEmpty()) {
    return NS_OK;
  }

  mDirtyRegion.Or(mDirtyRegion, aRect);
  if (TracePaintEnabled()) {
    MorphOSTrace("invalidate win=%p %d,%d %dx%d dirty=%d", (void*)this, aRect.x,
                 aRect.y, aRect.width, aRect.height,
                 (int)!mDirtyRegion.IsEmpty());
  }

  if (!mDirtyRegion.IsEmpty() && mAppShell) {
    mAppShell->SchedulePaint();
  }

  return NS_OK;
}

NS_IMETHODIMP
nsWindow::SetTitle(const nsAString& aTitle)
{
  // Intuition/MUI draw titles in the system charset, not UTF-8; normalize
  // Unicode punctuation and strip control chars/newlines before adopting.
  nsAutoCString system;
  mozilla::widget::MorphOSMUI::ConvertUTF16ToSystemText(aTitle, system);
  system.ReplaceChar("\r\n", ' ');
  char* title = ToNewCString(system);

  if (mMuiWindow) {
    MorphOSMUI::SetWindowTitle(mMuiWindow, title);
  } else if (mWindow && !mFullscreenBorderless) {
    // Intuition does not copy the title: it keeps reading the old mTitle
    // until this call, and the new buffer until the next SetTitle().
    // Skip while borderless fullscreen (WA_Title is 0) so Intuition never
    // tries to draw a titlebar; mTitle is still updated for framed restore.
    SetWindowTitles(mWindow, reinterpret_cast<CONST_STRPTR>(title), nullptr);
  }
  // Only now release the old buffer; Adopt keeps the pointer MUI/Intuition has.
  mTitle.Adopt(title);

  return NS_OK;
}

void*
nsWindow::GetNativeData(uint32_t aDataType)
{
  switch (aDataType) {
    case NS_NATIVE_WINDOW:
    case NS_NATIVE_WIDGET:
      // Open question 8: the native handle (struct Window *), as on gtk and
      // Windows, so that CreateChild() ends up passing the nsIWidget parent
      // (this is null for children, which makes CreateChild use |this|).
      return mWindow;

    case NS_NATIVE_DISPLAY:
      return mScreen;

    case NS_NATIVE_GRAPHIC:
      // Only for ContentClientBasic: retained layer buffers are created from
      // the GPU window target. The layer manager dies before every surface swap.
      return mSurface.GpuDrawTarget();

    case NS_NATIVE_SHELLWIDGET:
      return GetTopLevelWidget();

    case NS_RAW_NATIVE_IME_CONTEXT: {
      void* pseudoIMEContext = GetPseudoIMEContext();
      if (pseudoIMEContext) {
        return pseudoIMEContext;
      }
      // As on gtk: if this widget has no IME context, return |this| instead
      // of nullptr.
      return this;
    }

    default:
      NS_WARNING("nsWindow::GetNativeData called with bad value");
      return nullptr;
  }
}

NS_IMETHODIMP
nsWindow::DispatchEvent(mozilla::WidgetGUIEvent* aEvent, nsEventStatus& aStatus)
{
#ifdef DEBUG
  debug_DumpEvent(stdout, aEvent->mWidget, aEvent, "nsWindow(MorphOS)", 0);
#endif
  aStatus = nsEventStatus_eIgnore;
  nsIWidgetListener* listener = GetListener();
  if (listener) {
    aStatus = listener->HandleEvent(aEvent, mUseAttachedEvents);
  }

  return NS_OK;
}

NS_IMETHODIMP_(TextEventDispatcherListener*)
nsWindow::GetNativeTextEventDispatcherListener()
{
  static MorphOSKeyListener* listener = nullptr;
  if (!listener) {
    listener = new MorphOSKeyListener();
    /* The dispatcher only holds a weak reference.  Without this strong
     * reference the temporary nsCOMPtr in do_GetWeakReference() drops the
     * count to zero and deletes the listener, leaving the static dangling. */
    listener->AddRef();
  }
  return listener;
}

NS_IMETHODIMP_(void)
nsWindow::SetInputContext(const InputContext& aContext,
                          const InputContextAction& aAction)
{
  mInputContext = aContext;
  MorphOSInputTrace("input-context enabled=%d",
                    (int)aContext.mIMEState.mEnabled);
}

NS_IMETHODIMP_(InputContext)
nsWindow::GetInputContext()
{
  return mInputContext;
}

bool
nsWindow::DispatchCommandEvent(nsIAtom* aCommand)
{
  nsEventStatus status = nsEventStatus_eIgnore;
  WidgetCommandEvent event(true, nsGkAtoms::onAppCommand, aCommand, this);
  DispatchEvent(&event, status);
  return true;
}

bool
nsWindow::DispatchContentCommandEvent(EventMessage aMessage)
{
  nsEventStatus status = nsEventStatus_eIgnore;
  WidgetContentCommandEvent event(true, aMessage, this);
  DispatchEvent(&event, status);
  return true;
}

NS_IMETHODIMP_(bool)
nsWindow::ExecuteNativeKeyBinding(NativeKeyBindingsType aType,
                                  const WidgetKeyboardEvent& aEvent,
                                  DoCommandCallback aCallback,
                                  void* aCallbackData)
{
  MorphOSInputTrace("native-binding type=%d vk=0x%x key=%u mods=0x%x value=[%s]",
                    (int)aType, (unsigned)aEvent.mKeyCode,
                    aEvent.mKeyValue.IsEmpty() ? 0u
                                               : (unsigned)aEvent.mKeyValue[0],
                    (unsigned)aEvent.mModifiers,
                    NS_ConvertUTF16toUTF8(aEvent.mKeyValue).get());

  /* MorphOS has no native text widgets whose key bindings could be queried,
   * so the platform's bindings are the conventional Ctrl/Cmd combinations.
   * Gecko calls this from the editor's keypress listeners (single-line text
   * controls, textareas and contenteditable), which is also why KeyPress
   * events are no longer suppressed for Ctrl/Alt/Meta in DispatchKey. */
  if (!(aEvent.mModifiers & (MODIFIER_CONTROL | MODIFIER_META)) ||
      (aEvent.mModifiers & (MODIFIER_ALT | MODIFIER_OS))) {
    return false;
  }

  /* Printable keys have mKeyCode == 0 in eKeyPress (TextEventDispatcher
   * clears it), so the character has to come from mKeyValue. */
  uint32_t key = 0;
  if (!aEvent.mKeyValue.IsEmpty()) {
    key = aEvent.mKeyValue[0];
  } else if (aEvent.mKeyCode >= nsIDOMKeyEvent::DOM_VK_A &&
             aEvent.mKeyCode <= nsIDOMKeyEvent::DOM_VK_Z) {
    key = 'a' + (aEvent.mKeyCode - nsIDOMKeyEvent::DOM_VK_A);
  }
  if (key >= 'A' && key <= 'Z') {
    key += 'a' - 'A';
  }

  if (aEvent.mModifiers & MODIFIER_SHIFT) {
    if (key == 'z') {
      MorphOSInputTrace("native-binding cmd=redo");
      return DispatchContentCommandEvent(eContentCommandRedo);
    }
    MorphOSInputTrace("native-binding cmd=none");
    return false;
  }

  switch (key) {
    case 'c':
      MorphOSInputTrace("native-binding cmd=copy");
      aCallback(CommandCopy, aCallbackData);
      return true;
    case 'v':
      MorphOSInputTrace("native-binding cmd=paste");
      aCallback(CommandPaste, aCallbackData);
      return true;
    case 'x':
      MorphOSInputTrace("native-binding cmd=cut");
      aCallback(CommandCut, aCallbackData);
      return true;
    case 'a':
      MorphOSInputTrace("native-binding cmd=selectAll");
      aCallback(CommandSelectAll, aCallbackData);
      return true;
    case 'z':
      /* This tree has no CommandUndo/CommandRedo; undo and redo travel as
       * content commands (the same messages gtk dispatches). */
      MorphOSInputTrace("native-binding cmd=undo");
      return DispatchContentCommandEvent(eContentCommandUndo);
    case 'y':
      MorphOSInputTrace("native-binding cmd=redo");
      return DispatchContentCommandEvent(eContentCommandRedo);
    default:
      MorphOSInputTrace("native-binding cmd=none");
      return false;
  }
}

nsIWidgetListener*
nsWindow::GetListener()
{
  return mAttachedWidgetListener ? mAttachedWidgetListener : mWidgetListener;
}

LayoutDeviceIntPoint
nsWindow::ClientOffset() const
{
  if (!mWindow) {
    return LayoutDeviceIntPoint(0, 0);
  }
  if (mMuiArea && !mFullscreenBorderless) {
    return LayoutDeviceIntPoint(mAreaLeft, mAreaTop);
  }
  return LayoutDeviceIntPoint(mWindow->BorderLeft, mWindow->BorderTop);
}

LayoutDeviceIntPoint
nsWindow::ClientPointForMessage(struct IntuiMessage* aMessage)
{
  /* IEQUALIFIER_RELATIVEMOUSE is unreliable here: the MorphOS tablet driver
   * sets it on absolute events.  Treating MouseX/MouseY as deltas doubled
   * every point after the first event, so the mouse-up of a click landed at
   * twice the mouse-down position and no click ever completed. */
  LayoutDeviceIntPoint offset = ClientOffset();
  LayoutDeviceIntPoint point(aMessage->MouseX - offset.x,
                             aMessage->MouseY - offset.y);

  point.x = std::max<int32_t>(0, std::min<int32_t>(point.x, mBounds.width - 1));
  point.y = std::max<int32_t>(0, std::min<int32_t>(point.y, mBounds.height - 1));
  mLastMousePoint = point;

  return point;
}

void
nsWindow::InitMouseEvent(mozilla::WidgetMouseEvent& aEvent,
                         struct IntuiMessage* aMessage)
{
  aEvent.mRefPoint = ClientPointForMessage(aMessage);
  aEvent.mModifiers = ModifiersForQualifier(aMessage->Qualifier);
  aEvent.buttons = ButtonMaskForQualifier(aMessage->Qualifier);
  // WidgetEventTime's constructor stamps mTimeStamp with TimeStamp::Now().
}

/* Closes open popups (menus, context menus, XUL menulists), as widget/gtk's
 * CheckForRollup does.  A button press (aAlways false) rolls up unless it is
 * in the current popup or in a parent menu of the same chain, so menu items
 * and submenu parents keep working; it returns true when the popup asks for
 * the click to be eaten (nsMenuPopupFrame::ConsumeOutsideClicks, which also
 * covers the menu title that opened it).  The deactivation of a toplevel
 * (aAlways true) rolls up everything: popups are toolbar windows, clicking
 * one does not deactivate the toplevel. */
bool
nsWindow::CheckForRollup(const LayoutDeviceIntPoint& aScreenPoint,
                         bool aAlways)
{
  nsIRollupListener* rollupListener = GetActiveRollupListener();
  nsCOMPtr<nsIWidget> rollupWidget;
  if (rollupListener) {
    rollupWidget = rollupListener->GetRollupWidget();
  }
  if (!rollupWidget ||
      (!aAlways && rollupWidget->GetScreenBounds().Contains(aScreenPoint))) {
    return false;
  }

  uint32_t popupsToRollup = UINT32_MAX;
  AutoTArray<nsIWidget*, 5> widgetChain;
  uint32_t sameTypeCount =
    aAlways ? 0 : rollupListener->GetSubmenuWidgetChain(&widgetChain);
  for (uint32_t i = 0; i < widgetChain.Length(); ++i) {
    if (widgetChain[i]->GetScreenBounds().Contains(aScreenPoint)) {
      if (i < sameTypeCount) {
        return false;
      }
      popupsToRollup = sameTypeCount;
      break;
    }
  }

  nsCOMPtr<nsIWidget> kungFuDeathGrip(this);
  nsIntPoint point(aScreenPoint.x, aScreenPoint.y);
  bool consume = rollupListener->Rollup(popupsToRollup, true,
                                        aAlways ? nullptr : &point, nullptr);
  MorphOSInputTrace("rollup win=%p at %d,%d click=%d consume=%d", (void*)this,
                    aScreenPoint.x, aScreenPoint.y, (int)!aAlways,
                    (int)consume);
  return consume;
}

void
nsWindow::DispatchMouseButton(struct IntuiMessage* aMessage)
{
  bool pressed = !(aMessage->Code & IECODE_UP_PREFIX);
  uint16_t code = aMessage->Code & ~IECODE_UP_PREFIX;

  int16_t button;
  switch (code) {
    case IECODE_LBUTTON:
      button = WidgetMouseEvent::eLeftButton;
      break;
    case IECODE_RBUTTON:
      button = WidgetMouseEvent::eRightButton;
      break;
    case IECODE_MBUTTON:
      button = WidgetMouseEvent::eMiddleButton;
      break;
    default:
      MorphOSInputTrace("mouse-button: unknown code=0x%02x", (unsigned)code);
      return;
  }

  if (pressed) {
    // Unclamped, unlike ClientPointForMessage().
    LayoutDeviceIntPoint offset = ClientOffset();
    bool consumed = CheckForRollup(
      WidgetToScreenOffset() +
        LayoutDeviceIntPoint(aMessage->MouseX - offset.x,
                             aMessage->MouseY - offset.y),
      false);
    if (consumed || mIsDestroyed || !mWindow) {
      return;
    }
  }

  WidgetMouseEvent event(true, pressed ? eMouseDown : eMouseUp, this,
                         WidgetMouseEvent::eReal);
  event.button = button;
  InitMouseEvent(event, aMessage);
  int16_t buttonMask = button == WidgetMouseEvent::eLeftButton
    ? WidgetMouseEvent::eLeftButtonFlag
    : button == WidgetMouseEvent::eRightButton
      ? WidgetMouseEvent::eRightButtonFlag : WidgetMouseEvent::eMiddleButtonFlag;
  event.buttons = pressed ? event.buttons | buttonMask
                         : event.buttons & ~buttonMask;
  if (pressed) {
    bool sameClick = mClickCount && button == mLastClickButton &&
      std::abs(event.mRefPoint.x - mLastClickPoint.x) <=
        LookAndFeel::GetInt(LookAndFeel::eIntID_DragThresholdX, 4) &&
      std::abs(event.mRefPoint.y - mLastClickPoint.y) <=
        LookAndFeel::GetInt(LookAndFeel::eIntID_DragThresholdY, 4) &&
      DoubleClick(mLastClickSeconds, mLastClickMicros,
                   aMessage->Seconds, aMessage->Micros);
    mClickCount = sameClick ? mClickCount + 1 : 1;
    mLastClickPoint = event.mRefPoint;
    mLastClickSeconds = aMessage->Seconds;
    mLastClickMicros = aMessage->Micros;
    mLastClickButton = button;
  }
  event.mClickCount = button == mLastClickButton ? mClickCount : 1;

  MorphOSInputTrace("mouse-button %s win=%p button=%d at %d,%d mods=0x%x buttons=0x%x",
               pressed ? "down" : "up", (void*)this, (int)button,
               event.mRefPoint.x, event.mRefPoint.y, (unsigned)event.mModifiers,
               (unsigned)event.buttons);
  nsEventStatus status = DispatchInputEvent(&event);
  MorphOSInputTrace("mouse-button status=%d", (int)status);
  if (pressed && button == WidgetMouseEvent::eRightButton &&
      !mIsDestroyed && mEnabled) {
    WidgetMouseEvent contextMenuEvent(true, eContextMenu, this,
                                      WidgetMouseEvent::eReal);
    contextMenuEvent.button = button;
    InitMouseEvent(contextMenuEvent, aMessage);
    contextMenuEvent.buttons = event.buttons;
    DispatchInputEvent(&contextMenuEvent);
  }
}

void
nsWindow::DispatchMouseMove(struct IntuiMessage* aMessage)
{
  LayoutDeviceIntPoint point = ClientPointForMessage(aMessage);
  // Intuition keeps delivering IDCMP_MOUSEMOVE with coordinates outside the
  // window while the pointer is on the desktop or over another window (the
  // event is not clamped to the client area), so an event is not proof of
  // entry: check the raw position against the client rectangle.
  LayoutDeviceIntPoint offset = ClientOffset();
  int32_t rawX = aMessage->MouseX - offset.x;
  int32_t rawY = aMessage->MouseY - offset.y;
  bool inside = rawX >= 0 && rawY >= 0 && rawX < mBounds.width &&
                rawY < mBounds.height;
  // Popups are transient (menus, tooltips): Gecko opens/closes them and their
  // hover state belongs to the popup, whose own exit would clear the shared
  // document hover state and make nsXULTooltipListener hide the tooltip as
  // soon as it is shown.
  if (mWindowType != eWindowType_popup) {
    UpdateMouseInside(inside, LayoutDeviceIntPoint(rawX, rawY));
  }
  if (!inside || mIsDestroyed || !mEnabled) {
    // Do not turn an outside position into a DOM mousemove at the clamped
    // bottom-right corner: that hovered the wrong element.
    return;
  }

  WidgetMouseEvent event(true, eMouseMove, this, WidgetMouseEvent::eReal);
  InitMouseEvent(event, aMessage);

  MorphOSInputTrace("mouse-move win=%p at %d,%d mods=0x%x", (void*)this,
               event.mRefPoint.x, event.mRefPoint.y,
               (unsigned)event.mModifiers);
  DispatchInputEvent(&event);
}

/* Intuition has no pointer-leave message: a window simply stops receiving
 * IDCMP_MOUSEMOVE.  Hover state (CSS :hover, XUL tooltip timers) would stick
 * forever when the pointer moves to the desktop or another application, so
 * the screen pointer is compared against the client rectangle on every
 * IntuiTick (and the state is forced out when the window is deactivated).
 * eMouseExitFromWidget with eTopLevel is what makes EventStateManager run
 * GenerateMouseEnterExit() and clear the hover chain; gtk does the same from
 * GDK_LEAVE_NOTIFY. */
void
nsWindow::UpdateMouseInside(bool aInside, const LayoutDeviceIntPoint& aPoint)
{
  if (aInside == mMouseInside) {
    return;
  }
  mMouseInside = aInside;

  WidgetMouseEvent event(true,
                         aInside ? eMouseEnterIntoWidget : eMouseExitFromWidget,
                         this, WidgetMouseEvent::eReal);
  event.mRefPoint = aPoint;
  if (!aInside) {
    event.mExitFrom = WidgetMouseEvent::eTopLevel;
  }

  MorphOSInputTrace("mouse-%s win=%p at %d,%d", aInside ? "enter" : "exit",
                    (void*)this, aPoint.x, aPoint.y);
  DispatchInputEvent(&event);
}

void
nsWindow::CheckPointerInside()
{
  if (!mWindow || !mScreen || mWindowType == eWindowType_invisible ||
      mWindowType == eWindowType_popup) {
    return;
  }

  // Screen->MouseX/MouseY are the pointer position in screen coordinates,
  // the same space as mBounds (kept in sync by NEWSIZE/CHANGEWINDOW).
  int32_t x = mScreen->MouseX - mBounds.x;
  int32_t y = mScreen->MouseY - mBounds.y;
  bool inside = mIsShown && x >= 0 && y >= 0 && x < mBounds.width &&
                y < mBounds.height;
  UpdateMouseInside(inside, LayoutDeviceIntPoint(x, y));
}

void
nsWindow::InitKeyEvent(WidgetKeyboardEvent& aEvent,
                       struct IntuiMessage* aMessage)
{
  uint16_t code = aMessage->Code & ~IECODE_UP_PREFIX;

  aEvent.mModifiers = ModifiersForQualifier(aMessage->Qualifier);
  aEvent.mIsRepeat = (aMessage->Qualifier & IEQUALIFIER_REPEAT) != 0;
  aEvent.mCodeNameIndex = CodeNameIndexForRawKey(code);
  aEvent.mLocation =
    WidgetKeyboardEvent::ComputeLocationFromCodeValue(aEvent.mCodeNameIndex);

  KeyInfo info;
  if (SpecialKeyInfo(code, info)) {
    aEvent.mKeyCode = info.mKeyCode;
    aEvent.mKeyNameIndex = info.mKeyNameIndex;
    return;
  }

  /* keymap.library resolves dead keys from the two previous raw key downs,
   * which live in the InputEvent's position union (ie_Prev1DownCode/Qual,
   * ie_Prev2DownCode/Qual).  Intuition's IntuiMessage only carries the
   * current Code/Qualifier, so the widget keeps the history itself. */
  struct InputEvent inputEvent = {};
  inputEvent.ie_Class = IECLASS_RAWKEY;
  inputEvent.ie_SubClass = 0;
  inputEvent.ie_Code = code;
  inputEvent.ie_Qualifier =
    aMessage->Qualifier &
    (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT | IEQUALIFIER_CAPSLOCK |
     IEQUALIFIER_LALT | IEQUALIFIER_RALT | IEQUALIFIER_NUMERICPAD);
  inputEvent.ie_Prev1DownCode = mPrev1DownCode;
  inputEvent.ie_Prev1DownQual = mPrev1DownQual;
  inputEvent.ie_Prev2DownCode = mPrev2DownCode;
  inputEvent.ie_Prev2DownQual = mPrev2DownQual;

  MappedText text;
  if (!MapRawKeyText(inputEvent, text)) {
    /* A dead key produces no character of its own; reporting it as Dead
     * keeps TextEventDispatcher from generating an empty keypress. */
    if (!(aMessage->Code & IECODE_UP_PREFIX) &&
        !IsModifierRawKey(code)) {
      aEvent.mKeyNameIndex = KEY_NAME_INDEX_Dead;
    }
    return;
  }

  aEvent.mKeyCode = VirtualKeyForChar(text.mCharCode);
  if (aEvent.mLocation == nsIDOMKeyEvent::DOM_KEY_LOCATION_NUMPAD) {
    // Keypad keys have key codes of their own (Numpad5 is 101, not 53).
    uint32_t ch = text.mCharCode;
    if (ch >= '0' && ch <= '9') {
      aEvent.mKeyCode = nsIDOMKeyEvent::DOM_VK_NUMPAD0 + (ch - '0');
    } else if (ch == '*') {
      aEvent.mKeyCode = nsIDOMKeyEvent::DOM_VK_MULTIPLY;
    } else if (ch == '+') {
      aEvent.mKeyCode = nsIDOMKeyEvent::DOM_VK_ADD;
    } else if (ch == '-') {
      aEvent.mKeyCode = nsIDOMKeyEvent::DOM_VK_SUBTRACT;
    } else if (ch == '.' || ch == ',') {
      aEvent.mKeyCode = nsIDOMKeyEvent::DOM_VK_DECIMAL;
    } else if (ch == '/') {
      aEvent.mKeyCode = nsIDOMKeyEvent::DOM_VK_DIVIDE;
    }
  }
  aEvent.mKeyNameIndex = KEY_NAME_INDEX_USE_STRING;
  aEvent.mKeyValue.Assign(text.mText, text.mLength);
  aEvent.SetCharCode(text.mCharCode);
}

void
nsWindow::DispatchKey(struct IntuiMessage* aMessage)
{
  bool pressed = !(aMessage->Code & IECODE_UP_PREFIX);

  RefPtr<TextEventDispatcher> dispatcher = GetTextEventDispatcher();
  nsresult rv = dispatcher->BeginNativeInputTransaction();
  if (NS_WARN_IF(NS_FAILED(rv))) {
    MorphOSInputTrace("key: BeginNativeInputTransaction failed rv=%d", (int)rv);
    return;
  }

  WidgetKeyboardEvent keyEvent(true, pressed ? eKeyDown : eKeyUp, this);
  InitKeyEvent(keyEvent, aMessage);

  MorphOSInputTrace("key %s win=%p code=0x%02x vk=0x%x name=%d char=%u mods=0x%x prev=%02x/%02x %02x/%02x",
               pressed ? "down" : "up", (void*)this,
               (unsigned)(aMessage->Code & ~IECODE_UP_PREFIX),
               (unsigned)keyEvent.mKeyCode, (int)keyEvent.mKeyNameIndex,
               (unsigned)keyEvent.PseudoCharCode(),
               (unsigned)keyEvent.mModifiers,
               (unsigned)mPrev1DownCode, (unsigned)mPrev1DownQual,
               (unsigned)mPrev2DownCode, (unsigned)mPrev2DownQual);

  nsEventStatus status = nsEventStatus_eIgnore;
  bool dispatched = dispatcher->DispatchKeyboardEvent(
    keyEvent.mMessage, keyEvent, status, aMessage);
  MorphOSInputTrace("key dispatch=%d status=%d", (int)dispatched, (int)status);

  if (mIsDestroyed || !mEnabled) {
    return;
  }
  if (!pressed || !dispatched || status == nsEventStatus_eConsumeNoDefault) {
    if (pressed && dispatched) {
      UpdateDeadKeyState(aMessage->Code & ~IECODE_UP_PREFIX,
                         aMessage->Qualifier);
    }
    return;
  }

  /* Keypress events are dispatched for modified keys too: this is the path
   * that editor listeners use for native key bindings (Ctrl/Cmd+C/V/X/A/Z). */
  WidgetKeyboardEvent keypressEvent(true, eKeyPress, this);
  InitKeyEvent(keypressEvent, aMessage);

  /* The chrome/editor XBL key bindings match Ctrl+<letter> on the character
   * and call PreventDefault(), which makes nsTextInputListener skip its own
   * keypress handling (and therefore ExecuteNativeKeyBinding).  Dropping the
   * character from the keypress leaves the virtual key code in place, so the
   * XBL bindings no longer match but the editor's system-group listener still
   * receives the event and executes the platform binding.  Only do this
   * while an editor has the input context: on a plain page Ctrl+C has to
   * keep reaching the chrome binding that copies the page selection. */
  if (mInputContext.mIMEState.mEnabled != IMEState::DISABLED &&
      IsNativeEditShortcut(keypressEvent)) {
    keypressEvent.mKeyNameIndex = KEY_NAME_INDEX_Unidentified;
    keypressEvent.mKeyValue.Truncate();
    keypressEvent.SetCharCode(0);
  }

  dispatcher->MaybeDispatchKeypressEvents(keypressEvent, status, aMessage);
  MorphOSInputTrace("keypress name=%d char=%u status=%d",
               (int)keypressEvent.mKeyNameIndex,
               (unsigned)keypressEvent.mCharCode, (int)status);

  if (pressed && !mIsDestroyed && mEnabled) {
    UpdateDeadKeyState(aMessage->Code & ~IECODE_UP_PREFIX,
                       aMessage->Qualifier);
  }
}

void
nsWindow::UpdateDeadKeyState(uint16_t aCode, uint16_t aQualifier)
{
  if (IsModifierRawKey(aCode & ~IECODE_UP_PREFIX)) {
    return;
  }

  mPrev2DownCode = mPrev1DownCode;
  mPrev2DownQual = mPrev1DownQual;
  mPrev1DownCode = static_cast<uint8_t>(aCode & 0xFF);
  mPrev1DownQual = static_cast<uint8_t>(aQualifier & 0xFF);
}

void
nsWindow::DispatchWheel(struct IntuiMessage* aMessage)
{
  WidgetWheelEvent event(true, eWheel, this);
  event.mDeltaMode = nsIDOMWheelEvent::DOM_DELTA_LINE;
  // Sign convention matches widget/gtk: negative scrolls up/left.
  switch (aMessage->Code) {
    case NM_WHEEL_UP:
      event.mDeltaY = event.mLineOrPageDeltaY = -3;
      break;
    case NM_WHEEL_DOWN:
      event.mDeltaY = event.mLineOrPageDeltaY = 3;
      break;
    case NM_WHEEL_LEFT:
      event.mDeltaX = event.mLineOrPageDeltaX = -1;
      break;
    case NM_WHEEL_RIGHT:
      event.mDeltaX = event.mLineOrPageDeltaX = 1;
      break;
    default:
      return;
  }
  event.mRefPoint = ClientPointForMessage(aMessage);
  event.mModifiers = ModifiersForQualifier(aMessage->Qualifier);
  event.buttons = ButtonMaskForQualifier(aMessage->Qualifier);

  MorphOSInputTrace("wheel win=%p code=0x%02x at %d,%d", (void*)this,
               (unsigned)aMessage->Code, event.mRefPoint.x, event.mRefPoint.y);
  DispatchInputEvent(&event);
}

void
nsWindow::NotifyWindowResized(int32_t aWidth, int32_t aHeight)
{
  RefPtr<nsWindow> kungFuDeathGrip(this);
  if (mWidgetListener) {
    mWidgetListener->WindowResized(this, aWidth, aHeight);
  }
  if (!mIsDestroyed && mAttachedWidgetListener) {
    mAttachedWidgetListener->WindowResized(this, aWidth, aHeight);
  }
}

void
nsWindow::OnNativeResize()
{
  if (!mWindow) {
    return;
  }

  int32_t width = std::max<int32_t>(
    mWindow->Width - mWindow->BorderLeft - mWindow->BorderRight, 0);
  int32_t height = std::max<int32_t>(
    mWindow->Height - mWindow->BorderTop - mWindow->BorderBottom, 0);

  UpdateNativeSizeConstraints();
  mPendingMaximize = false;
  UpdateSizeModeFromNative();
  if (width == mBounds.width && height == mBounds.height &&
      !mResizeRetryDelayMs) {
    return;
  }

  mBounds.SetRect(mWindow->LeftEdge + mWindow->BorderLeft,
                  mWindow->TopEdge + mWindow->BorderTop, width, height);
  if (mWindowType == eWindowType_toplevel && mSizeMode == nsSizeMode_Normal &&
      !mHasFullscreenGeometry && !mAppIcon) {
    mNormalBounds = mBounds;
    mHasNormalBounds = true;
  }
  if (!PrepareNativeResize()) {
    return;
  }

  // Open question 7: Intuition may resize the window once after creation;
  // this notification is also what makes Gecko reflow to the final size.
  NotifyWindowResized(width, height);

  if (!mIsDestroyed) {
    Invalidate(LayoutDeviceIntRect(0, 0, width, height));
  }
}

/* ---------------------------------------------------------------------------
 * cgxvideo video overlay (GPU-REVIEW §1-§3, phase 1: video only).
 *
 * One plane per window, created on the first eligible frame with OWB's contract
 * (owbbrowserclass.cpp:3755: planar 420, colour key, no backfill, double
 * buffered) plus the scaler filter, and positioned by the four indent tags in
 * client coordinates.  The plane has no clip list and no z-order: the colour
 * key decides per pixel, so a destination rectangle more than a few pixels
 * outside the client goes to the CPU path; a sliver over the edge is cropped
 * (OverlayGeometry).  The layer tree is rebuilt on every tab switch, so the
 * handle lives here, detached whenever it must not show and deleted only in the
 * destroy path, after the layers are gone.
 */

/* cgxvideo.library base.  -D_NO_PPCINLINE leaves the clib prototypes in place
 * and libauto resolves them through this symbol; opened once, closed in
 * CloseAllAtExit(). */
__attribute__((visibility("default"))) struct Library* CGXVideoBase = nullptr;

/* GetVLayerAttr's answer for an attribute it cannot provide; also the state of
 * mOverlayKey before the driver's key has been read. */
static const uint32_t kOverlayKeyUnset = static_cast<uint32_t>(-1);

/* Where the overlay's decisions land besides the ring.  The ring is 256 KiB and
 * startup overruns it, and a process that shows a black rectangle may not
 * survive to be interrogated, so every "attached", "detached", "create refused",
 * "screen unusable" and veto reason is also appended to overlay.log in
 * $MOZ_MORPHOS_LOG_DIR (PROGDIR: when unset), flushed per line.  A bare name,
 * not "PROGDIR:overlay.log": MorphOSTraceFile passes a name with a ':' through
 * verbatim and resolves a bare one with MorphOSLogPath, which is what keeps a
 * read-only CD lane writable and the logs beside the profile.  Only a launch
 * that sets MOZ_MORPHOS_OVERLAY to something other than an off value writes
 * the file: that is a tester asking for it.  The overlay itself is on by
 * default (MorphOSOverlayEnabled), and normal use creates no file; the ring
 * line is written either way. */
static const char kOverlayLog[] = "overlay.log";

/* "SetEnv X 0" is not an unset on MorphOS 3.21
 * (dev/notes/overlay-phase1-x5000-2026-11-03/REPORT.md), so the off switch is
 * a value. */
static bool
OverlayEnvOff(const char* aValue)
{
  return !strcmp(aValue, "0") || !strcasecmp(aValue, "off") ||
         !strcasecmp(aValue, "no");
}

bool
MorphOSOverlayEnabled()
{
  // The first caller is a paint (BasicImageLayer::Paint), on the main thread
  // and after the prefs are loaded.
  static const bool enabled = [] {
    const char* env = getenv("MOZ_MORPHOS_OVERLAY");
    if (env && OverlayEnvOff(env)) {
      return false;
    }
    return mozilla::Preferences::GetBool("morphos.video.overlay", true);
  }();
  return enabled;
}

void
OverlayTrace(const char* aFmt, ...)
{
  char msg[256];
  va_list ap;
  // It cannot change inside the process.
  static const bool kToFile = [] {
    const char* env = getenv("MOZ_MORPHOS_OVERLAY");
    return env && !OverlayEnvOff(env);
  }();

  va_start(ap, aFmt);
  vsnprintf(msg, sizeof(msg), aFmt, ap);
  va_end(ap);
  if (kToFile) {
    // MorphOSTraceFile writes the ring line too.
    MorphOSTraceFile(kOverlayLog, "%s", msg);
  } else {
    MorphOSTrace("%s", msg);
  }
}

bool
nsWindow::OverlayUsable(uint32_t aSrcWidth)
{
  if (!mOverlayProbed) {
    mOverlayProbed = true;
    if (!CGXVideoBase) {
      CGXVideoBase = OpenLibrary("cgxvideo.library", 43);
      if (!CGXVideoBase) {
        OverlayTrace("overlay: no cgxvideo.library");
        mOverlayUnavailable = true;
        return false;
      }
    }
    const ULONG features = QueryVLayerAttr(mScreen, VSQ_SupportedFeatures);
    const ULONG formats = QueryVLayerAttr(mScreen, VSQ_SupportedFormats);
    mOverlayMaxWidth = QueryVLayerAttr(mScreen, VSQ_MaxWidth);
    // >= 24 bpp is mandatory, not a nicety: on a 16-bit screen the key is
    // dithered on its way to the displayable bitmap and the plane never shows.
    const ULONG depth = mScreen && mScreen->RastPort.BitMap ?
      GetCyberMapAttr(mScreen->RastPort.BitMap, CYBRMATTR_DEPTH) : 0;
    if ((features & (VSQ_FEAT_OVERLAY | VSQ_FEAT_COLORKEYING)) !=
            (VSQ_FEAT_OVERLAY | VSQ_FEAT_COLORKEYING) ||
        !(formats & VSQ_FMT_YUV420_PLANAR) || depth < 24) {
      OverlayTrace("overlay: screen unusable features=%#lx formats=%#lx "
                   "maxWidth=%lu depth=%lu", (unsigned long)features,
                   (unsigned long)formats, (unsigned long)mOverlayMaxWidth,
                   (unsigned long)depth);
      mOverlayUnavailable = true;
    }
  }
  // Too wide is not fatal: another video may fit, so this is not denied for
  // the window's life.
  return !mOverlayUnavailable && aSrcWidth <= mOverlayMaxWidth;
}

/* Lock count still to report base/modulo/size for after a reported create. */
static uint32_t sOverlayLayoutTraces;

bool
nsWindow::OverlayCreate(uint32_t aSrcWidth, uint32_t aSrcHeight)
{
  // A refusal for lack of memory is retried, but not on every frame.
  if (!mOverlayCreateAfter.IsNull() && TimeStamp::Now() < mOverlayCreateAfter) {
    return false;
  }
  ULONG error = VOERR_OK;
  struct TagItem tags[] = {
    {VOA_SrcType, SRCFMT_YCbCr420},
    {VOA_UseColorKey, TRUE},
    {VOA_UseBackfill, FALSE},
    {VOA_DoubleBuffer, TRUE},
    // Filtered scaling, as SDL sets it.
    {VOA_UseFilter, TRUE},
    {VOA_SrcWidth, aSrcWidth},
    {VOA_SrcHeight, aSrcHeight},
    {VOA_Error, reinterpret_cast<IPTR>(&error)},
    {TAG_DONE, 0}
  };
  mOverlay = CreateVLayerHandleTagList(mScreen, tags);
  if (!mOverlay) {
    /* Plane memory comes back: another program's plane (MPlayer, Wayfarer,
     * another BlueFox window), GPU textures.  Since the handle is freed with
     * its video, a re-create on every tab switch or scroll-back may meet that,
     * so those two errors only hold the create off for a second, and so does a
     * refusal without a code (the autodoc does not promise one).  Any other
     * refusal is for good: a card without a plane (Evergreen) refuses at every
     * size, and a mode or format refusal does not change either. */
    const bool temporary = error == VOERR_OK || error == VOERR_NOOVLMEMORY ||
                           error == VOERR_NOMEMORY;
    static uint32_t refusals;
    ++refusals;
    if ((refusals & (refusals - 1)) == 0)
      OverlayTrace("overlay: create refused %ux%u error=%lu%s n=%lu",
                   (unsigned)aSrcWidth, (unsigned)aSrcHeight,
                   (unsigned long)error, temporary ? " retry in 1 s" : "",
                   (unsigned long)refusals);
    if (temporary) {
      mOverlayCreateAfter = TimeStamp::Now() + TimeDuration::FromSeconds(1);
    } else {
      mOverlayUnavailable = true;
    }
    return false;
  }
  static uint32_t creates;
  ++creates;
  if ((creates & (creates - 1)) == 0) {
    OverlayTrace("overlay: create %ux%u n=%lu", (unsigned)aSrcWidth,
                 (unsigned)aSrcHeight, (unsigned long)creates);
    // Two locks: the second shows the other buffer's base.
    sOverlayLayoutTraces = 2;
  }
  mOverlaySrcWidth = aSrcWidth;
  mOverlaySrcHeight = aSrcHeight;
  mOverlayKey = kOverlayKeyUnset;
  mOverlaySerial = 0;
  return true;
}

/* Phase 2a sub-gate of the overlay, so one binary can run a phase-1 arm and a
 * 2a arm.  Presence of MOZ_MORPHOS_OVERLAY_2A means on: "SetEnv X 0" is not an
 * unset on MorphOS 3.21 (dev/notes/overlay-phase1-x5000-2026-11-03/REPORT.md). */
static bool
OverlayExcludeKey()
{
  static const bool enabled =
    MorphOSOverlayEnabled() && getenv("MOZ_MORPHOS_OVERLAY_2A");
  return enabled;
}

bool
nsWindow::OverlayAttach(const IntRect& aDest)
{
  const int32_t clientWidth = mBounds.width;
  const int32_t clientHeight = mBounds.height;
  int32_t leftIndent = aDest.x;
  int32_t topIndent = aDest.y;
  int32_t rightIndent = clientWidth - 1 - aDest.XMost();
  int32_t bottomIndent = clientHeight - 1 - aDest.YMost();
  if (mMuiWindow && !mFullscreenBorderless && mWindow) {
    // cgxvideo indents are relative to Intuition's inner border edges, while
    // aDest is relative to BlueFoxArea's (mAreaLeft, mAreaTop).
    leftIndent = (mAreaLeft - mWindow->BorderLeft) + aDest.x;
    topIndent = (mAreaTop - mWindow->BorderTop) + aDest.y;
    rightIndent = (mWindow->Width - mWindow->BorderRight) - 1 -
                  (mAreaLeft + aDest.XMost());
    bottomIndent = (mWindow->Height - mWindow->BorderBottom) - 1 -
                   (mAreaTop + aDest.YMost());
  }
  // The indents are ULONG.  A destination ending at the client edge gives -1
  // here, which would wrap to 4G and move the plane off screen; 0 is the
  // closest the tag can express.
  auto indent = [](int32_t aPixels) {
    return static_cast<IPTR>(aPixels > 0 ? aPixels : 0);
  };
  struct TagItem tags[] = {
    {VOA_LeftIndent, indent(leftIndent)},
    {VOA_TopIndent, indent(topIndent)},
    // OWB and SDL both subtract one from the right and bottom indents; without
    // it the last column and row of the destination stay key colour.
    {VOA_RightIndent, indent(rightIndent)},
    {VOA_BottomIndent, indent(bottomIndent)},
    {VOA_ColorKeyFill, FALSE},
    {TAG_DONE, 0}
  };
  if (mOverlayAttached) {
    // Scroll and scale only move the indents; the buffer layout is unchanged.
    if (!mOverlayDest.IsEqualEdges(aDest)) {
      SetVLayerAttrTagList(mOverlay, tags);
      // Only what was asked of the driver, not proof the plane moved.
      OverlayTrace("overlay: move-request src=%ux%u dst=%d,%d %dx%d "
                   "client=%d,%d %dx%d indents=%lu,%lu,%lu,%lu",
                   (unsigned)mOverlaySrcWidth, (unsigned)mOverlaySrcHeight,
                   (int)aDest.x, (int)aDest.y, (int)aDest.width,
                   (int)aDest.height, (int)mBounds.x, (int)mBounds.y,
                   (int)clientWidth, (int)clientHeight,
                   (unsigned long)tags[0].ti_Data,
                   (unsigned long)tags[1].ti_Data,
                   (unsigned long)tags[2].ti_Data,
                   (unsigned long)tags[3].ti_Data);
      mOverlayDest = aDest;
      // The key is still in the native bitmap where the old rect was; the new
      // rect has to be uploaded once before it may be skipped.
      mOverlayKeyOnNative = false;
    }
    return true;
  }
  if (AttachVLayerTagList(mOverlay, mWindow, tags)) {
    // Retried on every frame (the plane may be free again later), so the line
    // is throttled like the vetoes: per frame it would fill the ring, and
    // overlay.log on a tester's launch.
    static uint32_t failures;
    if (++failures == 1 || (failures & 255) == 0)
      OverlayTrace("overlay: attach failed n=%lu", (unsigned long)failures);
    return false;
  }
  mOverlayAttached = true;
  mOverlayDest = aDest;
  mOverlayKeyOnNative = false;
  OverlayTrace("overlay: attached src=%ux%u dst=%d,%d %dx%d "
               "indents=%lu,%lu,%lu,%lu",
               (unsigned)mOverlaySrcWidth, (unsigned)mOverlaySrcHeight,
               (int)aDest.x, (int)aDest.y, (int)aDest.width, (int)aDest.height,
               (unsigned long)tags[0].ti_Data, (unsigned long)tags[1].ti_Data,
               (unsigned long)tags[2].ti_Data, (unsigned long)tags[3].ti_Data);
  return true;
}

void
nsWindow::OverlayDetach(bool aDelete)
{
  mOverlayOwner = nullptr;
  mOverlayLive = false;
  // A re-attached plane may scan either buffer: the next frame is copied.
  mOverlaySerial = 0;
  if (mOverlayAttached && mOverlay) {
    if (DetachVLayer(mOverlay)) {
      OverlayTrace("overlay: detach failed");
    } else {
      // The matching attach line is what proves a resize or tab switch really
      // re-claims the plane; without this the trace cannot tell "never
      // detached" from "reattached silently".
      OverlayTrace("overlay: detached delete=%d", (int)aDelete);
    }
    mOverlayAttached = false;
    /* The plane's destination is about to be forgotten, and it is the only
     * rect whose pixels change on a detach: the native bitmap holds the key
     * there (mOverlayKeyOnNative was true) and the plane covered it on the
     * glass, so after mOverlayAttached goes false those pixels are stale key
     * colour.  Nothing else on the window moved. */
    const LayoutDeviceIntRect formerDest =
      LayoutDeviceIntRect::FromUnknownRect(mOverlayDest);
    mOverlayDest.SetEmpty();
    // Nothing guarantees the native bitmap holds the key any more: the next
    // frame must upload what the CPU path paints there (phase 2a).
    mOverlayKeyOnNative = false;
    if (OverlayExcludeKey()) {
      /* A detach that happens outside a paint (the layer tree went away, the
       * surface was reallocated) has no damage of its own, and the key would
       * stay on the glass where the plane was.  One repaint of the destination
       * settles it: it is where the upload and the blit put the real pixels
       * back, on a frame that no longer takes the 2a path.  A detach without a
       * destination cannot happen (OverlayAttach refuses an empty one); the
       * full client is the fallback so a stale rect can never be left behind
       * by a malformed state. */
      if (formerDest.IsEmpty()) {
        Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
      } else {
        Invalidate(formerDest);
      }
    }
  }
  if (aDelete && mOverlay) {
    DeleteVLayerHandle(mOverlay);
    mOverlay = nullptr;
    mOverlayKey = kOverlayKeyUnset;
  }
}

/* Eligibility, exactly GPU-REVIEW §3: I420 8-bit with 2x2 chroma, no skip,
 * BT601 or BT709, translate and scale with no rotation or flip, and a
 * destination rectangle inside the client give or take a cropped sliver (the
 * plane has no clip list).
 * The picture may be a crop of a padded coded frame -- H.264 crops its
 * macroblock padding -- so it only has to sit inside the planes on an even
 * offset.
 *
 * BT709 is accepted by default, on the same plane path as BT601.  The chip's
 * matrix is CCIR-601 only (cgxvideo exposes no matrix, range or colourimetry
 * tag at all), so 709 coefficients put through it shift colour: up to ~52
 * levels on saturated green, ~7 mean per channel, ~2 on skin -- visible on
 * graphics, invisible on faces.  Wayfarer, the only shipping MorphOS browser,
 * does exactly the same for every clip without even looking at the frame's
 * colour space, so parity argues for the default rather than an opt-in.
 * MOZ_MORPHOS_OVERLAY_NO709 is the escape hatch for accuracy comparisons: its
 * presence refuses 709 and keeps those frames on the CPU path.  Set it to any
 * value, including 0 -- presence is the switch.
 *
 * Each veto traces itself.  A silent false left "why is there no overlay"
 * unanswerable from a trace, which cost a session.  A veto repeats on every
 * paint of the layer, so each reason reports its first occurrence and then the
 * powers of two, with a counter per reason: a reason that first fires after
 * another has already been counted still gets its first line, and one that
 * keeps firing grows the log logarithmically rather than per frame. */
static bool
OverlayVetoReport(uint32_t& aCount)
{
  ++aCount;
  return (aCount & (aCount - 1)) == 0;
}

static bool
OverlayGeometry(const layers::PlanarYCbCrData& aData, const Matrix& aMatrix,
                const IntRect& aClient, const IntRect& aVisible,
                IntRect* aDest, IntRect* aSrc)
{
  static const bool kRefuse709 = getenv("MOZ_MORPHOS_OVERLAY_NO709") != nullptr;
  if (aData.mYUVColorSpace != YUVColorSpace::BT601 &&
      !(aData.mYUVColorSpace == YUVColorSpace::BT709 && !kRefuse709)) {
    static uint32_t vetoes;
    if (OverlayVetoReport(vetoes))
      OverlayTrace("overlay: veto reason=colourspace %d no709=%d n=%lu",
                   int(aData.mYUVColorSpace), int(kRefuse709),
                   (unsigned long)vetoes);
    return false;
  }
  if (aData.mYSkip || aData.mCbSkip || aData.mCrSkip) {
    static uint32_t vetoes;
    if (OverlayVetoReport(vetoes))
      OverlayTrace("overlay: veto reason=skip y=%d cb=%d cr=%d n=%lu",
                   int(aData.mYSkip), int(aData.mCbSkip), int(aData.mCrSkip),
                   (unsigned long)vetoes);
    return false;
  }
  if ((aData.mPicX & 1) || (aData.mPicY & 1) ||
      aData.mPicSize.width < 8 || aData.mPicSize.height < 2 ||
      aData.mPicX + aData.mPicSize.width > aData.mYSize.width ||
      aData.mPicY + aData.mPicSize.height > aData.mYSize.height) {
    static uint32_t vetoes;
    if (OverlayVetoReport(vetoes))
      OverlayTrace("overlay: veto reason=pic %d,%d %dx%d in %dx%d n=%lu",
                   int(aData.mPicX), int(aData.mPicY),
                   int(aData.mPicSize.width), int(aData.mPicSize.height),
                   int(aData.mYSize.width), int(aData.mYSize.height),
                   (unsigned long)vetoes);
    return false;
  }
  if (aData.mCbCrSize.width != aData.mYSize.width / 2 ||
      aData.mCbCrSize.height != aData.mYSize.height / 2) {
    static uint32_t vetoes;
    if (OverlayVetoReport(vetoes))
      OverlayTrace("overlay: veto reason=chroma %dx%d want %dx%d n=%lu",
                   int(aData.mCbCrSize.width), int(aData.mCbCrSize.height),
                   int(aData.mYSize.width / 2), int(aData.mYSize.height / 2),
                   (unsigned long)vetoes);
    return false;
  }
  if (aData.mYStride < aData.mYSize.width ||
      aData.mCbCrStride < aData.mCbCrSize.width) {
    static uint32_t vetoes;
    if (OverlayVetoReport(vetoes))
      OverlayTrace("overlay: veto reason=stride y=%d cbcr=%d need %d/%d n=%lu",
                   int(aData.mYStride), int(aData.mCbCrStride),
                   int(aData.mYSize.width), int(aData.mCbCrSize.width),
                   (unsigned long)vetoes);
    return false;
  }
  if (aMatrix.HasNonAxisAlignedTransform() || aMatrix._11 <= 0.0 ||
      aMatrix._22 <= 0.0) {
    static uint32_t vetoes;
    if (OverlayVetoReport(vetoes))
      OverlayTrace("overlay: veto reason=matrix scale=%g,%g n=%lu",
                   double(aMatrix._11), double(aMatrix._22),
                   (unsigned long)vetoes);
    return false;
  }
  const Rect exact = aMatrix.TransformBounds(
    Rect(0, 0, aData.mPicSize.width, aData.mPicSize.height));
  const IntRect dest = RoundedToInt(exact);
  /* A few pixels past the client edge (YouTube's lite player is 1402 px wide
   * at x=-1 in a 1400 px window) are cropped rather than vetoed: 1 % of the
   * plane per edge, at least 4 px.  cgxvideo's plane wants an even X/Y, so the
   * clipped rect moves to even edges, outwards while it stays inside the
   * client and the layer's visible rect, inwards otherwise.  The source is
   * cropped by the same scale, on even offsets for the 2x2 chroma. */
  const int32_t slackX = std::max<int32_t>(4, dest.width / 100);
  const int32_t slackY = std::max<int32_t>(4, dest.height / 100);
  IntRect adj = dest.Intersect(aClient);
  const IntRect room = aClient.Intersect(aVisible);
  if (adj.x & 1) {
    const int32_t d = adj.x - 1 >= room.x ? -1 : 1;
    adj.x += d;
    adj.width -= d;
  }
  if (adj.y & 1) {
    const int32_t d = adj.y - 1 >= room.y ? -1 : 1;
    adj.y += d;
    adj.height -= d;
  }
  auto even = [](float aV) { return int32_t(floorf(aV / 2 + 0.5f)) * 2; };
  const float scaleX = exact.width / aData.mPicSize.width;
  const float scaleY = exact.height / aData.mPicSize.height;
  const int32_t x0 = std::max<int32_t>(0, even((adj.x - exact.x) / scaleX));
  const int32_t y0 = std::max<int32_t>(0, even((adj.y - exact.y) / scaleY));
  const int32_t x1 = std::min<int32_t>(aData.mPicSize.width & -2,
                                       even((adj.XMost() - exact.x) / scaleX));
  const int32_t y1 = std::min<int32_t>(aData.mPicSize.height & -2,
                                       even((adj.YMost() - exact.y) / scaleY));
  const IntRect src(x0, y0, x1 - x0, y1 - y0);
  if (dest.IsEmpty() || dest.x < -slackX || dest.y < -slackY ||
      dest.XMost() > aClient.width + slackX ||
      dest.YMost() > aClient.height + slackY ||
      adj.IsEmpty() || src.width < 8 || src.height < 2) {
    static uint32_t vetoes;
    if (OverlayVetoReport(vetoes))
      OverlayTrace("overlay: veto reason=dest %d,%d %dx%d client %dx%d n=%lu",
                   int(dest.x), int(dest.y), int(dest.width), int(dest.height),
                   int(aClient.width), int(aClient.height),
                   (unsigned long)vetoes);
    return false;
  }
  if (!adj.IsEqualEdges(dest) || x0 || y0 ||
      x1 != (aData.mPicSize.width & -2) || y1 != (aData.mPicSize.height & -2)) {
    static uint32_t adjusts;
    if (OverlayVetoReport(adjusts))
      OverlayTrace("overlay: adjust dest=%d,%d %dx%d crop=%d,%d %dx%d "
                   "from %d,%d %dx%d n=%lu", int(adj.x), int(adj.y),
                   int(adj.width), int(adj.height), int(src.x), int(src.y),
                   int(src.width), int(src.height), int(dest.x), int(dest.y),
                   int(dest.width), int(dest.height), (unsigned long)adjusts);
  }
  *aDest = adj;
  *aSrc = src;
  return true;
}

void
nsWindow::OverlayForget(layers::ImageLayer* aOwner)
{
  if (mOverlayOwner == aOwner) {
    OverlayDetach();
  }
}

bool
nsWindow::OverlayPresent(const layers::PlanarYCbCrData& aData,
                         const Matrix& aLayerToDevice, const DrawTarget* aTarget,
                         layers::ImageLayer* aOwner, const IntRect& aVisible,
                         IntRect* aDest, uint32_t* aKey, bool aExcludeKey,
                         int32_t aSerial)
{
  mOverlayAsked = true;
  /* Decided before any guard: the flag describes this paint, not whether a
   * plane ended up attached.  A refused present must not leave the previous
   * frame's "skip the key" behind. */
  mOverlayExcludeKey = aExcludeKey;
  if (!aDest || !aKey || mOverlayUnavailable || !mWindow || !mScreen) {
    // Which opening guard stopped the plane: a closed cgxvideo.library
    // (unavailable), a window not yet on a screen, or a caller that passed no
    // destination/key.  Throttled like the layer-side skips.
    const char* why = !aDest ? "dest" : !aKey ? "key"
                    : mOverlayUnavailable ? "unavailable"
                    : !mWindow ? "window" : "screen";
    static uint32_t skips;
    if (++skips == 1 || (skips & 255) == 0)
      OverlayTrace("overlay: present-reject %s n=%lu", why,
                   (unsigned long)skips);
    return false;
  }
  // There can be only one plane: while a layer owns it, every other planar
  // image on the page uses the CPU path (GPU-REVIEW §1).  The test is on the
  // owner, not the handle: a resize or tab switch detaches and clears the
  // owner but keeps the handle, so requiring a match against a live handle
  // rejected every layer that came after the first.
  if (mOverlayOwner && mOverlayOwner != aOwner) {
    return false;
  }
  // aTarget is the window surface only when no ancestor pushed a group (mask,
  // a non-OVER blend, opacity with siblings, 3D).  Inside a group the plane
  // would sit in group coordinates and its key be composited at the group's
  // opacity, so only the direct case is ours; the CPU path has to run, and a
  // plane we already own has to go.
  if (aTarget != mSurface.DrawTarget()) {
    static uint32_t skips;
    if (++skips == 1 || (skips & 255) == 0)
      OverlayTrace("overlay: skip target n=%lu", (unsigned long)skips);
    OverlayDetach();
    return false;
  }

  IntRect dest;
  IntRect src;
  if (!OverlayGeometry(aData, aLayerToDevice,
                       IntRect(0, 0, mBounds.width, mBounds.height), aVisible,
                       &dest, &src) ||
      // The plane has no clip list, and OverlayGeometry ignores CSS overflow
      // clips: a picture that is not entirely inside what its layer paints
      // would draw outside the video.  Phase 2a cannot leave that rect out of
      // the upload either, so it is a veto in both phases.
      !aVisible.Contains(dest)) {
    // The owner's frame stopped being eligible: leave the plane, and let the
    // CPU path below repaint the same rectangle (it repaints the key too).
    OverlayDetach();
    return false;
  }

  // Chroma is subsampled 2x2, so both sides are even (OverlayGeometry).  OWB
  // aligns the same way (AcinerellaVideoDecoder.cpp:295), not by 8: a multiple
  // of 8 would drop up to seven real columns and stretch the rest into place.
  const uint32_t width = src.width;
  const uint32_t height = src.height;
  if (mOverlay && (width != mOverlaySrcWidth || height != mOverlaySrcHeight)) {
    // The buffer layout is fixed at creation; a new source size recreates it.
    OverlayDetach(true);
  }
  if (!mOverlay && (!OverlayUsable(width) || !OverlayCreate(width, height))) {
    return false;
  }
  if (!OverlayAttach(dest)) {
    return false;
  }
  /* A repaint that shows no new frame (controls, progress bar, hover): the
   * plane is still attached and its front buffer already holds this image with
   * this crop, so the lock, the copy and the swap would buy nothing.  The
   * serial, not the plane pointers: the decoder recycles buffers for new
   * frames.  A move only changed the indents (OverlayAttach). */
  if (!aSerial || aSerial != mOverlaySerial || !src.IsEqualEdges(mOverlayCrop)) {
    if (!OverlayUpload(aData, src)) {
      return false;
    }
    mOverlaySerial = aSerial;
    mOverlayCrop = src;
  } else if (PaintWallEnabled()) {
    ++sOverlayRepeats;
  }
  mOverlayOwner = aOwner;
  mOverlayLayout = aData;
  mOverlayLive = true;
  *aDest = dest;
  *aKey = mOverlayKey;
  return true;
}

bool
nsWindow::OverlayUpload(const layers::PlanarYCbCrData& aData,
                        const IntRect& aSrc)
{
  UBYTE* base = nullptr;
  ULONG modulo = 0;
  uint32_t pitch = 0;
  uint32_t chromaPitch = 0;
  uint32_t chromaWidth = 0;
  bool layout = false;
  {
    /* LockVLayer is where a frame waits for the previous SwapVLayerBuffer flip
     * to complete (see the comment on that call below), so the wait belongs in
     * this bracket with the attribute reads that are only valid inside the
     * lock.  The clock read on the way out lands after the wait and, like the
     * one on the way in, outside the surface's native bitmap lock. */
    AutoPaintWall lockWall(sLockWall);
    if (!LockVLayer(mOverlay)) {
      OverlayDetach();
      return false;
    }
    if (mOverlayKey == kOverlayKeyUnset) {
      // The key is only defined inside the lock; an unlocked read is not the
      // attribute at all (it returned 0 and 0x100010 for the same handle).
      const uint32_t key = GetVLayerAttr(mOverlay, VOA_ColorKey);
      if (key == kOverlayKeyUnset) {
        UnlockVLayer(mOverlay);
        // A driver that cannot name its own key cannot be driven through it, so
        // this is not retried per frame.
        OverlayTrace("overlay: driver reports no colour key");
        mOverlayUnavailable = true;
        OverlayDetach(true);
        return false;
      }
      mOverlayKey = key;
      static bool keyLogged;
      if (!keyLogged) {
        keyLogged = true;
        OverlayTrace("overlay: key=%08lx", (unsigned long)key);
      }
    }
    base = reinterpret_cast<UBYTE*>(GetVLayerAttr(mOverlay, VOA_BaseAddress));
    modulo = GetVLayerAttr(mOverlay, VOA_Modulo);
    // Planar YV12: Y at the base, then Cb and Cr.  The reported pitch is two
    // bytes per pixel, so the byte pitch is modulo>>1 and the chroma pitch half
    // of that (re-3.20/report-radeon.md:33-37, AcinerellaVideoDecoder.cpp:706).
    pitch = modulo >> 1;
    chromaPitch = pitch >> 1;
    chromaWidth = mOverlaySrcWidth >> 1;
    // The driver may give a different plane than requested; anything but the
    // exact layout would show uninitialised columns instead of the frame.
    const ULONG planeWidth = GetVLayerAttr(mOverlay, VOA_Width);
    const ULONG planeHeight = GetVLayerAttr(mOverlay, VOA_Height);
    if (sOverlayLayoutTraces) {
      --sOverlayLayoutTraces;
      OverlayTrace("overlay: layout base=%p modulo=%u width=%u height=%u",
                   (void*)base, (unsigned)modulo, (unsigned)planeWidth,
                   (unsigned)planeHeight);
    }
    layout = base && pitch >= mOverlaySrcWidth &&
             chromaPitch >= chromaWidth &&
             planeWidth == mOverlaySrcWidth &&
             planeHeight == mOverlaySrcHeight;
  }
  if (layout) {
    /* The YV12 copy: 1.38 MB of PIO writes into the plane at 1280x720, the
     * cost that used to hide inside the paint bracket.  Both clock reads are
     * inside the VLayer lock -- there is nowhere else to put them -- which is
     * safe: cgxvideo's lock is a driver lock, not the native bitmap lock that
     * UploadRect takes. */
    AutoPaintWall copyWall(sCopyWall);
    // The crop starts at (mPicX,mPicY) + src inside the padded planes, all
    // even; the chroma planes are subsampled 2x2, so their origin is half.
    const int32_t picX = aData.mPicX + aSrc.x;
    const int32_t picY = aData.mPicY + aSrc.y;
    const UBYTE* yPlane = aData.mYChannel + picY * aData.mYStride + picX;
    const UBYTE* cbPlane = aData.mCbChannel +
      (picY >> 1) * aData.mCbCrStride + (picX >> 1);
    const UBYTE* crPlane = aData.mCrChannel +
      (picY >> 1) * aData.mCbCrStride + (picX >> 1);
    UBYTE* cb = base + pitch * mOverlaySrcHeight;
    UBYTE* cr = cb + chromaPitch * (mOverlaySrcHeight >> 1);
    /* The scaler may fetch past the frame's last column: 854 px leaves 42
     * bytes of luma and 21 of chroma padding per row (modulo 1792), and the
     * chroma row is 427 wide, odd.  Those bytes were never written, which
     * showed a 1-2 px magenta strip at the right edge of an 854x480 video.
     * Each row's padding repeats its last pixel, so whatever the scaler reads
     * there is the edge colour. */
    const uint32_t lumaPad = pitch - mOverlaySrcWidth;
    const uint32_t chromaPad = chromaPitch - chromaWidth;
    const uint32_t chromaHeight = mOverlaySrcHeight >> 1;
    // The edge pixel is read from the decoder's planes, not back from VRAM.
    if (lumaPad == 0 && pitch == uint32_t(aData.mYStride)) {
      memcpy(base, yPlane, size_t(pitch) * mOverlaySrcHeight);
    } else {
      for (uint32_t row = 0; row < mOverlaySrcHeight; ++row) {
        const UBYTE* in = yPlane + row * aData.mYStride;
        UBYTE* out = base + row * pitch;
        memcpy(out, in, mOverlaySrcWidth);
        if (lumaPad) {
          memset(out + mOverlaySrcWidth, in[mOverlaySrcWidth - 1], lumaPad);
        }
      }
    }
    if (chromaPad == 0 && chromaPitch == uint32_t(aData.mCbCrStride)) {
      memcpy(cb, cbPlane, size_t(chromaPitch) * chromaHeight);
      memcpy(cr, crPlane, size_t(chromaPitch) * chromaHeight);
    } else {
      for (uint32_t row = 0; row < chromaHeight; ++row) {
        const UBYTE* inCb = cbPlane + row * aData.mCbCrStride;
        UBYTE* outCb = cb + row * chromaPitch;
        memcpy(outCb, inCb, chromaWidth);
        if (chromaPad) {
          memset(outCb + chromaWidth, inCb[chromaWidth - 1], chromaPad);
        }
      }
      for (uint32_t row = 0; row < chromaHeight; ++row) {
        const UBYTE* inCr = crPlane + row * aData.mCbCrStride;
        UBYTE* outCr = cr + row * chromaPitch;
        memcpy(outCr, inCr, chromaWidth);
        if (chromaPad) {
          memset(outCr + chromaWidth, inCr[chromaWidth - 1], chromaPad);
        }
      }
    }
  }
  {
    // Measurement only: on a GART plane the driver may blit to VRAM and wait
    // for idle here or in the swap (OVERLAY-speedups-morphos.md §4).
    AutoPaintWall unlockWall(sUnlockWall);
    UnlockVLayer(mOverlay);
  }
  if (!layout) {
    // Never leave an attached plane we could not fill: it would scan whatever
    // the last frame left in that buffer.
    OverlayDetach();
    return false;
  }
  // Returns before the flip: the next frame's LockVLayer is what waits for
  // vblank, so the stall lands one paint later.
  {
    AutoPaintWall swapWall(sSwapWall);
    SwapVLayerBuffer(mOverlay);
  }
  return true;
}

/* The fields OverlayGeometry and OverlayUpload read, other than the plane
 * pointers: a frame that matches the last accepted one passes the same vetoes
 * and takes the same crop. */
static bool
OverlaySameLayout(const layers::PlanarYCbCrData& aA,
                  const layers::PlanarYCbCrData& aB)
{
  return aA.mYSize == aB.mYSize && aA.mCbCrSize == aB.mCbCrSize &&
         aA.mYStride == aB.mYStride && aA.mCbCrStride == aB.mCbCrStride &&
         aA.mPicX == aB.mPicX && aA.mPicY == aB.mPicY &&
         aA.mPicSize == aB.mPicSize && aA.mYSkip == aB.mYSkip &&
         aA.mCbSkip == aB.mCbSkip && aA.mCrSkip == aB.mCrSkip &&
         aA.mYUVColorSpace == aB.mYUVColorSpace;
}

bool
nsWindow::OverlayPushFrame(layers::ImageContainer* aContainer)
{
  /* Live: the last paint over the plane's rect presented this layer, so the
   * key, the destination and everything painted over the video are already in
   * the window bitmap; only the plane's picture changes.  A window that is
   * not shown has no visible plane: the paint path decides. */
  if (!mOverlayLive || !mOverlayAttached || !mOverlayOwner || !mIsShown ||
      mIsDestroyed || mOverlayOwner->GetContainer() != aContainer) {
    return false;
  }
  layers::AutoLockImage lock(aContainer);
  layers::Image* image = lock.GetImage(TimeStamp::Now());
  const layers::PlanarYCbCrData* data =
    image && image->GetFormat() == ImageFormat::PLANAR_YCBCR ?
      image->AsPlanarYCbCrImage()->GetData() : nullptr;
  if (!data || !OverlaySameLayout(*data, mOverlayLayout)) {
    // A new size, crop origin, stride or format is the paint path's decision,
    // and until it presents again the plane takes no pushes.
    mOverlayLive = false;
    return false;
  }
  AutoPaintWall pushWall(sPushWall);
  if (image->GetSerial() != mOverlaySerial) {
    if (!OverlayUpload(*data, mOverlayCrop)) {
      // Detached: the invalidate the caller falls back to repaints the key.
      return false;
    }
    mOverlaySerial = image->GetSerial();
  }
  // One line per 256 pushes proves the path ran from the log alone.
  static uint32_t pushes;
  if (++pushes == 1 || (pushes & 255) == 0)
    OverlayTrace("overlay: push n=%lu", (unsigned long)pushes);
  // mozPaintedFrames and IsDueImagePainted, as a painted frame.
  aContainer->NotifyPainted(image);
  return true;
}

bool
nsWindow::ReallocateSurface(WindowSurfaceMorphOS* aPrepared)
{
  if (!aPrepared && mSurface.IsValid() && mSurface.Width() == mBounds.width &&
      mSurface.Height() == mBounds.height) {
    return true;
  }

  if (mBounds.width <= 0 || mBounds.height <= 0) {
    InvalidateNativeSnapshot();
    OverlayDetach();
    if (mLayerManager) {
      mLayerManager->Destroy();
      mLayerManager = nullptr;
    }
    mSurface.Free();
    mAlphaSurface.Free();
    InvalidateNativeSnapshot();
    return false;
  }

  if (!mScreen) {
    // A virtual child has no screen and no native buffer; it resizes without
    // one and the caller must still notify Gecko.
    return false;
  }

  // Swap on success: the new buffer exists before anything that refers to the
  // old one is touched, so a failed allocation (the full-screen case) leaves
  // the live surface, the layer manager and the plane in place and the window
  // keeps painting at its old size instead of going black.
  WindowSurfaceMorphOS next;
  if (aPrepared) {
    next.Swap(*aPrepared);
  } else {
    mSurface.TrimGpuCache();
    if (!next.Allocate(mScreen, mBounds.width, mBounds.height,
                       GpuOwner(), AllowVramSurface())) {
      MorphOSTrace("surface: realloc failed %dx%d keep %dx%d largest=%lu",
                   (int)mBounds.width, (int)mBounds.height,
                   (int)mSurface.Width(), (int)mSurface.Height(),
                   (unsigned long)AvailMem(MEMF_LARGEST));
      return false;
    }
  }

  InvalidateNativeSnapshot();

  // Retained layers refer to the old surface size, for native and Gecko resizes.
  // The plane's indents are client-relative, so it cannot survive a resize.
  OverlayDetach();
  if (mLayerManager) {
    mLayerManager->Destroy();
    mLayerManager = nullptr;
  }

  // Layers and the plane are gone, so the old buffer can be dropped now.  It
  // leaves in `next`, whose destructor frees it at the end of this function:
  // after the native resize requests and before the caller notifies Gecko.
  mSurface.Swap(next);

  if (mIsTransparent &&
      !mAlphaSurface.Allocate(mScreen, mSurface.Width(), mSurface.Height(),
                              nullptr, false)) {
    SetTransparencyMode(eTransparencyOpaque);
  }
  InvalidateNativeSnapshot();
  return true;
}

void
nsWindow::OnIDCMPMessage(struct IntuiMessage* aMessage)
{
  if (mIsDestroyed || !mWindow) {
    return;
  }

  if (!mEnabled) {
    switch (aMessage->Class) {
      case IDCMP_ACTIVEWINDOW:
        for (nsWindow* window = sWindowList; window; window = window->mNextWindow) {
          if (!window->mIsModal || !window->mEnabled || !window->mWindow ||
              !window->mIsShown || window->mIsDestroyed) {
            continue;
          }
          for (nsIWidget* parent = window->GetParent(); parent;
               parent = parent->GetParent()) {
            if (parent == this) {
              MorphOSInputTrace("input-blocked activation win=%p modal=%p",
                                (void*)this, (void*)window);
              ActivateWindow(window->mWindow);
              return;
            }
          }
        }
        // Fall through: disabled parents must not receive Gecko activation.
      case IDCMP_CLOSEWINDOW:
      case IDCMP_GADGETUP:
      case IDCMP_MOUSEBUTTONS:
      case IDCMP_MOUSEMOVE:
      case IDCMP_RAWKEY:
      case IDCMP_INTUITICKS:
        MorphOSInputTrace("input-blocked win=%p class=0x%08x", (void*)this,
                          (unsigned)aMessage->Class);
        return;
    }
  }

  if (aMessage->Class != IDCMP_INTUITICKS) {
    MorphOSInputTrace("idcmp win=%p class=0x%08x code=0x%04x qual=0x%04x mouse=%d,%d",
                 (void*)this, (unsigned)aMessage->Class,
                 (unsigned)aMessage->Code, (unsigned)aMessage->Qualifier,
                 (int)aMessage->MouseX, (int)aMessage->MouseY);
  }

  switch (aMessage->Class) {
    case IDCMP_REFRESHWINDOW:
      // The window image is damaged: put the back buffer back up.  This is
      // the only blit that runs while Intuition owns the layer, hence inside
      // BeginRefresh/EndRefresh.
      if (mSurface.IsValid()) {
        // No trace file I/O or level-3 pause while Intuition holds the
        // layer lock: that alone would stall every window on the screen.
        MorphOSGPUCallLine("present: window refresh (its lines are held)");
        MorphOSGPUCallLinesHeld(1);
        BeginRefresh(mWindow);
        BlitRegionLocked(
          LayoutDeviceIntRegion(LayoutDeviceIntRect(0, 0, mSurface.Width(),
                                                    mSurface.Height())), false);
        EndRefresh(mWindow, TRUE);
        MorphOSGPUCallLinesHeld(0);
        MorphOSGPUCallLine("present: window refresh done");
      } else {
        BeginRefresh(mWindow);
        EndRefresh(mWindow, TRUE);
      }
      break;

    case IDCMP_NEWSIZE:
      OnNativeResize();
      break;

    case IDCMP_CHANGEWINDOW: {
      // Also sent for a depth change (WindowToFront on a shown popup): only
      // real size/position changes are reported.  Intuition can deliver a
      // resize on IDCMP_CHANGEWINDOW before or without IDCMP_NEWSIZE, so run
      // OnNativeResize() whenever client dimensions changed (it is idempotent
      // if IDCMP_NEWSIZE follows immediately).
      const int32_t oldX = mBounds.x;
      const int32_t oldY = mBounds.y;
      const int32_t x = mWindow->LeftEdge + mWindow->BorderLeft;
      const int32_t y = mWindow->TopEdge + mWindow->BorderTop;
      const int32_t width = std::max<int32_t>(
        mWindow->Width - mWindow->BorderLeft - mWindow->BorderRight, 0);
      const int32_t height = std::max<int32_t>(
        mWindow->Height - mWindow->BorderTop - mWindow->BorderBottom, 0);
      if (width != mBounds.width || height != mBounds.height) {
        OnNativeResize();
      } else {
        UpdateSizeModeFromNative();
      }
      if (!mIsDestroyed && (x != oldX || y != oldY)) {
        mBounds.x = x;
        mBounds.y = y;
        if (mWindowType == eWindowType_toplevel &&
            mSizeMode == nsSizeMode_Normal &&
            !mHasFullscreenGeometry && !mAppIcon) {
          mNormalBounds = mBounds;
          mHasNormalBounds = true;
        }
        if (mWidgetListener) {
          mWidgetListener->WindowMoved(this, mBounds.x, mBounds.y);
        }
      }
      break;
    }

    case IDCMP_GADGETUP: {
      struct Gadget* gadget = static_cast<struct Gadget*>(aMessage->IAddress);
      if (gadget && gadget->GadgetID == ETI_Iconify) {
        IconifyWindow();
      }
      break;
    }

    case IDCMP_CLOSEWINDOW:
      if (mWindowType == eWindowType_invisible) {
        MorphOSTrace("window-close: ignored for invisible window");
        break;
      }
      if (mWidgetListener) {
        mWidgetListener->RequestWindowClose(this);
      }
      break;

    case IDCMP_ACTIVEWINDOW:
      if (mWidgetListener) {
        mWidgetListener->WindowActivated();
      }
      // Re-entering an activated window has no native event either.
      if (!mIsDestroyed && mEnabled) {
        CheckPointerInside();
      }
      break;

    case IDCMP_INACTIVEWINDOW:
      // The pointer may have left without a leave event (Intuition has none);
      // a deactivated window must not keep a hover highlight either.
      if (mWindowType != eWindowType_popup) {
        UpdateMouseInside(false, mLastMousePoint);
        // Another window took over: close our popups, as gtk does on
        // focus-out.  A popup's own INACTIVEWINDOW (it gets one after each
        // show) is excluded by the type test above.
        if (!mIsDestroyed && mWindow) {
          CheckForRollup(LayoutDeviceIntPoint(0, 0), true);
        }
        if (mIsDestroyed || !mWindow) {
          break;
        }
      }
      if (!mIsDestroyed && mWidgetListener) {
        mWidgetListener->WindowDeactivated();
      }
      break;

    case IDCMP_MOUSEBUTTONS:
      DispatchMouseButton(aMessage);
      break;

    case IDCMP_MOUSEMOVE:
      DispatchMouseMove(aMessage);
      break;

    case IDCMP_RAWKEY: {
      // Poseidon maps the 5th mouse button to 0x7F (not named in SDK headers).
      const uint16_t kNMButtonFifth = 0x7F;
      uint16_t code = aMessage->Code & ~IECODE_UP_PREFIX;
      if (code == NM_WHEEL_UP || code == NM_WHEEL_DOWN ||
          code == NM_WHEEL_LEFT || code == NM_WHEEL_RIGHT) {
        // NewMouse releases end a wheel key; they are not another scroll tick.
        if (!(aMessage->Code & IECODE_UP_PREFIX)) {
          DispatchWheel(aMessage);
        }
        break;
      }
      if (code == NM_BUTTON_FOURTH || code == kNMButtonFifth) {
        if (!(aMessage->Code & IECODE_UP_PREFIX)) {
          DispatchCommandEvent(code == NM_BUTTON_FOURTH ? nsGkAtoms::Back
                                                        : nsGkAtoms::Forward);
        }
        break;
      }
      DispatchKey(aMessage);
      break;
    }

    case IDCMP_INTUITICKS:
      // Intuition's substitute for pointer-leave: compare the screen pointer
      // with the client rectangle (see CheckPointerInside()).
      {
        static uint32_t sTickCount = 0;
        if ((++sTickCount % 100) == 0) {
          MorphOSInputTrace("intuiticks %u win=%p", (unsigned)sTickCount,
                            (void*)this);
        }
      }
      CheckPointerInside();
      break;

    default:
      break;
  }
}

already_AddRefed<nsWindow::DrawTarget>
nsWindow::StartRemoteDrawingInRegion(LayoutDeviceIntRegion& aInvalidRegion,
                                     BufferMode* aBufferMode)
{
  if (mIsDestroyed || !mSurface.IsValid()) {
    return nullptr;
  }

  if (aBufferMode) {
    // We blit the back buffer ourselves, so nothing above has to buffer.
    *aBufferMode = BufferMode::BUFFER_NONE;
  }

  // Drawing may change RAM even when native upload later fails.
  InvalidateNativeSnapshot();
  if (!mSurface.Lock()) {
    return nullptr;
  }

  // The buffer *is* the client area, so the target needs no translation to
  // the client origin (open question 4: revisit if the client area ever
  // differs from what the buffer covers).
  RefPtr<DrawTarget> dt = mSurface.DrawTarget();
  return dt.forget();
}

void
nsWindow::EndRemoteDrawingInRegion(DrawTarget* aDrawTarget,
                                   LayoutDeviceIntRegion& aInvalidRegion)
{
  if (aDrawTarget) {
    aDrawTarget->Flush();
  }

  // Finish the logical RAM paint. The native bitmap is mapped later, only
  // while UploadRect copies the completed dirty pixels.
  /* Keep the file at the newest frame: a fresh profile has no window size,
   * gfx initialisation takes ~40 s, and the guest screenshots are taken
   * earlier than the first real paint.  Every window is dumped, including the
   * hidden one, because the first frames of the visible windows are still
   * useful when the window manager keeps them covered. */
  /* Off by default: this is ~2 MB and ~650k fwrite() calls per frame, which
   * makes a paint tens of milliseconds long and turns any repaint loop into
   * "the shell never idles".  Set MOZ_MORPHOS_DUMP_FRAMES=1 in the guest
   * environment when a frame is needed for a screenshot. */
  static const bool dumpFrames = getenv("MOZ_MORPHOS_DUMP_FRAMES") != nullptr;
  if (dumpFrames && mSurface.IsLocked()) {
    // Disk, not RAM: the file is read after the process is gone; a launcher on
    // a read-only CD points MOZ_MORPHOS_LOG_DIR at a writable drawer.
    char ppmPath[512];
    MorphOSLogPath("bluefox-window.ppm", ppmPath, sizeof(ppmPath));
    if (mSurface.DumpPPM(ppmPath)) {
      MorphOSTrace("window: dump type=%d %dx%d path=%s", (int)mWindowType,
                   (int)mSurface.Width(), (int)mSurface.Height(), ppmPath);
    }
  }
  mSurface.Unlock();
}

void
nsWindow::BlitRegionLocked(const LayoutDeviceIntRegion& aRegion,
                           bool aNeedsUpload)
{
  if (!mWindow || !mSurface.IsValid()) {
    return;
  }

  AutoPaintWall present(sPresentWall);

  // A dirty paint/resize/mode change or failed upload invalidates this cache.
  // Partial successful uploads alone never establish whole-image coherence.
  const bool needsUpload = aNeedsUpload || !mNativeSnapshotCurrent ||
    mSurface.IsLocked() || (mIsTransparent && !mAlphaSurface.IsValid());
  bool uploadedFullImage = false;
  bool failed = false;
  if (needsUpload) {
    InvalidateNativeSnapshot();
  }
  const uint64_t snapshotGeneration = mNativeSnapshotGeneration;

  /* Phase 2a (MOZ_MORPHOS_OVERLAY_2A): the plane is presenting mOverlayDest
   * from its own buffer, so those pixels are already on the glass and the key
   * underneath them does not have to be uploaded every frame.  That upload is
   * what the paint wall measured as ~10 ms per frame at 1280x720.  The native
   * bitmap keeps the key (phase 1), because the blit below, an
   * IDCMP_REFRESHWINDOW and the first frame after a detach still read it. */
  const bool excludeKey = needsUpload && mOverlayAttached &&
    mOverlayKeyOnNative && !mIsTransparent && OverlayExcludeKey() &&
    mOverlayExcludeKey;
  const LayoutDeviceIntRect keyRect =
    LayoutDeviceIntRect::FromUnknownRect(mOverlayDest);
  LayoutDeviceIntRegion upload;
  if (excludeKey) {
    upload = aRegion;
    upload.Sub(upload, keyRect);
  }
  const LayoutDeviceIntRegion& uploadRegion = excludeKey ? upload : aRegion;

  struct RastPort* rastPort = mWindow->RPort;
  static bool sLoggedOrigin = false;
  // Per-rectangle formatting is useful for diagnostics, not ordinary painting.
  static const bool traceBlit = getenv("MOZ_MORPHOS_TRACE_BLIT") != nullptr;
  if (!sLoggedOrigin) {
    sLoggedOrigin = true;
    /* Settle the RastPort origin question empirically: if rp_OriginX already
     * includes the border, drawing at (0,0) is the client top-left and the
     * destination needs no offset. */
    int layerLeft = -1, layerTop = -1;
    if (rastPort->Layer) {
      layerLeft = (int)rastPort->Layer->bounds.MinX;
      layerTop = (int)rastPort->Layer->bounds.MinY;
    }
    MorphOSTrace("blit-origin layer=%d,%d win=%d,%d border=%d,%d size=%dx%d",
                 layerLeft, layerTop,
                 (int)mWindow->LeftEdge, (int)mWindow->TopEdge,
                 (int)mWindow->BorderLeft, (int)mWindow->BorderTop,
                 (int)mBounds.width, (int)mBounds.height);
  }

  /* Two passes when the key rect is excluded, one pass otherwise: the upload
   * walks uploadRegion (aRegion without mOverlayDest), the blit walks
   * blitRegion below, which is uploadRegion for the excluded case.  The blit
   * may skip the key rect because the native bitmap holds the key there and
   * the plane covers exactly that rect on the glass, so copying it would put
   * key pixels back under a plane that already shows the frame -- 80 % of the
   * blit on a 1300x880 client with a 1280x720 video.  The skip rides on the
   * same predicate as the upload skip: mOverlayKeyOnNative is cleared whenever
   * the destination moves, the plane detaches or an upload fails, and then
   * excludeKey is false and both passes walk the full region -- which is what
   * puts the key back on the bitmap for IDCMP_REFRESHWINDOW and for the first
   * frame after a detach. */
  if (needsUpload) {
    if (!mIsTransparent) {
      if (mNativeSnapshotGeneration != snapshotGeneration) {
        InvalidateNativeSnapshot();
        // The key may not have reached the glass: no pushes until a paint.
        mOverlayLive = false;
        return;
      }
      AutoTArray<IntRect, 8> dirtyRects;
      for (auto iter = uploadRegion.RectIter(); !iter.Done(); iter.Next()) {
        const LayoutDeviceIntRect& rect = iter.Get();
        if (rect.IsEmpty()) {
          continue;
        }
        if (PaintWallEnabled()) {
          // Uploaded rects and pixels: this is the region the 2a predicate leaves
          // after subtracting the key, not the whole damage.
          PaintWallDamage(rect.width, rect.height);
        }
        dirtyRects.AppendElement(rect.ToUnknownRect());
        if (rect.x == 0 && rect.y == 0 && rect.width == mSurface.Width() &&
            rect.height == mSurface.Height()) {
          uploadedFullImage = true;
        }
      }
      if (!dirtyRects.IsEmpty()) {
        bool uploaded;
        {
          // UploadRects takes and releases the surface's bitmap lock itself, so
          // both clock reads here land outside any lock.
          AutoPaintWall upload(sUploadWall);
          uploaded = mSurface.UploadRects(dirtyRects.Elements(),
                                          dirtyRects.Length());
        }
        if (!uploaded) {
          failed = true;
          MorphOSTrace("blit: dirty upload failed");
        }
      }
    } else {
      for (auto iter = uploadRegion.RectIter(); !iter.Done(); iter.Next()) {
        if (mNativeSnapshotGeneration != snapshotGeneration) {
          InvalidateNativeSnapshot();
          // The key may not have reached the glass: no pushes until a paint.
          mOverlayLive = false;
          return;
        }
        const LayoutDeviceIntRect& rect = iter.Get();
        if (rect.IsEmpty()) {
          continue;
        }
        if (PaintWallEnabled()) {
          PaintWallDamage(rect.width, rect.height);
        }
        // Intuition consumes straight ARGB, while Cairo must retain premultiplied
        // pixels for subsequent paints. Never unpremultiply the drawing buffer.
        if (!mSurface.CopyStraightAlphaRect(mAlphaSurface,
                                            rect.ToUnknownRect())) {
          failed = true;
          MorphOSTrace("blit: straight-alpha copy failed");
          continue;
        }
        bool uploaded;
        {
          AutoPaintWall upload(sUploadWall);
          uploaded = mAlphaSurface.UploadRect(rect.ToUnknownRect());
        }
        if (!uploaded) {
          failed = true;
          MorphOSTrace("blit: dirty upload failed");
          continue;
        }
        if (rect.x == 0 && rect.y == 0 && rect.width == mSurface.Width() &&
            rect.height == mSurface.Height()) {
          uploadedFullImage = true;
        }
      }
    }
  }

  /* The blit range: the same region the upload just walked when the key rect is
   * excluded, the untouched damage otherwise.  uploadRegion aliases aRegion in
   * the non-excluded case; the conditional keeps that explicit for the next
   * reader who changes uploadRegion. */
  const LayoutDeviceIntRegion& blitRegion = excludeKey ? uploadRegion : aRegion;
  for (auto iter = blitRegion.RectIter(); !failed && !iter.Done(); iter.Next()) {
    if (mNativeSnapshotGeneration != snapshotGeneration) {
      InvalidateNativeSnapshot();
      // The key may not have reached the glass: no pushes until a paint.
      mOverlayLive = false;
      return;
    }
    const LayoutDeviceIntRect& rect = iter.Get();
    if (rect.IsEmpty()) {
      continue;
    }
    struct BitMap* bitmap =
      (mIsTransparent ? mAlphaSurface : mSurface).BitMap();
    /* Minterm 0xC0 is source copy. The window's RastPort is window-relative
     * (its Layer starts at 0,0 and LeftEdge/TopEdge are the screen position),
     * so the client area starts at (BorderLeft, BorderTop) inside it. */
    {
      AutoPaintWall blit(sBlitWall);
      BltBitMapRastPort(bitmap, rect.x, rect.y, rastPort,
                        mWindow->BorderLeft + rect.x,
                        mWindow->BorderTop + rect.y, rect.width, rect.height,
                        0xC0);
    }
    if (traceBlit) {
      MorphOSTrace("blit win=%p %d,%d %dx%d", (void*)mWindow, rect.x, rect.y,
                   rect.width, rect.height);
    }
  }
  MorphOSGPUCallLine("present: blitted%s", failed ? " (upload failed)" : "");
  if (needsUpload) {
    // While the plane is attached the image is never fully coherent in the
    // native bitmap, so the cache stays false and a detach costs one full
    // upload on a frame the CPU path repaints anyway.
    mNativeSnapshotCurrent = !mOverlayAttached && uploadedFullImage && !failed &&
      mNativeSnapshotGeneration == snapshotGeneration;
  }
  if (failed) {
    // A failed or partial upload leaves the native bitmap without part of the
    // key: the next frame has to upload the dest again.
    mOverlayKeyOnNative = false;
    // Nor is the key on the glass there: pushed frames would stay hidden
    // behind stale pixels with no paint to repair them.
    mOverlayLive = false;
  } else if (needsUpload && mOverlayAttached && !mIsTransparent &&
             aRegion.Contains(keyRect)) {
    // This frame uploaded the key rect (it was not excluded yet: the attach
    // frame, a moved dest, or a resize), so the native bitmap holds the key
    // there from now on and the next frame may leave it out.
    mOverlayKeyOnNative = true;
  }
}

void
nsWindow::BlitRegionToMUI(struct RastPort* aRastPort,
                          int32_t aOffsetX, int32_t aOffsetY,
                          int32_t aAreaWidth, int32_t aAreaHeight,
                          const LayoutDeviceIntRegion& aRegion,
                          bool aNeedsUpload)
{
  if (!mWindow || !aRastPort || !mSurface.IsValid() ||
      aAreaWidth <= 0 || aAreaHeight <= 0) {
    return;
  }

  AutoPaintWall present(sPresentWall);

  const bool needsUpload = aNeedsUpload || !mNativeSnapshotCurrent ||
    mSurface.IsLocked();
  bool uploadedFullImage = false;
  bool failed = false;
  if (needsUpload) {
    InvalidateNativeSnapshot();
  }
  const uint64_t snapshotGeneration = mNativeSnapshotGeneration;

  const bool excludeKey = needsUpload && mOverlayAttached &&
    mOverlayKeyOnNative && OverlayExcludeKey() && mOverlayExcludeKey;
  const LayoutDeviceIntRect keyRect =
    LayoutDeviceIntRect::FromUnknownRect(mOverlayDest);
  LayoutDeviceIntRegion upload;
  if (excludeKey) {
    upload = aRegion;
    upload.Sub(upload, keyRect);
  }
  const LayoutDeviceIntRegion& uploadRegion = excludeKey ? upload : aRegion;

  const int32_t maxW = std::min<int32_t>(aAreaWidth, mSurface.Width());
  const int32_t maxH = std::min<int32_t>(aAreaHeight, mSurface.Height());
  const LayoutDeviceIntRect clipBounds(0, 0, maxW, maxH);

  if (needsUpload) {
    if (mNativeSnapshotGeneration != snapshotGeneration) {
      InvalidateNativeSnapshot();
      mOverlayLive = false;
      return;
    }
    AutoTArray<IntRect, 8> dirtyRects;
    for (auto iter = uploadRegion.RectIter(); !iter.Done(); iter.Next()) {
      const LayoutDeviceIntRect rect = iter.Get().Intersect(clipBounds);
      if (rect.IsEmpty()) {
        continue;
      }
      if (PaintWallEnabled()) {
        PaintWallDamage(rect.width, rect.height);
      }
      dirtyRects.AppendElement(rect.ToUnknownRect());
      if (rect.x == 0 && rect.y == 0 && rect.width == mSurface.Width() &&
          rect.height == mSurface.Height()) {
        uploadedFullImage = true;
      }
    }
    if (!dirtyRects.IsEmpty()) {
      bool uploaded;
      {
        AutoPaintWall uploadWall(sUploadWall);
        uploaded = mSurface.UploadRects(dirtyRects.Elements(),
                                        dirtyRects.Length());
      }
      if (!uploaded) {
        failed = true;
        MorphOSTrace("blit-mui: dirty upload failed");
      }
    }
  }

  const LayoutDeviceIntRegion& blitRegion = excludeKey ? uploadRegion : aRegion;
  for (auto iter = blitRegion.RectIter(); !failed && !iter.Done(); iter.Next()) {
    if (mNativeSnapshotGeneration != snapshotGeneration) {
      InvalidateNativeSnapshot();
      mOverlayLive = false;
      return;
    }
    const LayoutDeviceIntRect rect = iter.Get().Intersect(clipBounds);
    if (rect.IsEmpty()) {
      continue;
    }
    struct BitMap* bitmap = mSurface.BitMap();
    {
      AutoPaintWall blit(sBlitWall);
      BltBitMapRastPort(bitmap, rect.x, rect.y, aRastPort,
                        aOffsetX + rect.x, aOffsetY + rect.y,
                        rect.width, rect.height, 0xC0);
    }
  }

  if (needsUpload) {
    mNativeSnapshotCurrent = !mOverlayAttached && uploadedFullImage && !failed &&
      mNativeSnapshotGeneration == snapshotGeneration;
  }
  if (failed) {
    mOverlayKeyOnNative = false;
    mOverlayLive = false;
  } else if (needsUpload && mOverlayAttached && aRegion.Contains(keyRect)) {
    mOverlayKeyOnNative = true;
  }
}

void
nsWindow::BlitRegion(const LayoutDeviceIntRegion& aRegion)
{
  if (!mWindow || aRegion.IsEmpty() || !mSurface.IsValid()) {
    return;
  }

  if (mMuiArea && !mFullscreenBorderless) {
    mPendingBlitRegion.Or(mPendingBlitRegion, aRegion);
    mHasPendingBlit = true;
    MorphOSMUI::RedrawArea(mMuiArea, false);
    return;
  }

  /* BeginRefresh/EndRefresh belong to IDCMP_REFRESHWINDOW only: the pair
   * installs the window's damage list as the clip list and clears it, which
   * would make an ordinary frame's blit silently disappear.  The refresh
   * handler calls BlitRegionLocked() itself, inside its own pair. */
  BlitRegionLocked(aRegion);
}

static const uint32_t kLiveResizeDebounceMs = 60;

/* static */ void
nsWindow::LiveResizeTimerCallback(nsITimer* aTimer, void* aClosure)
{
  nsWindow* self = static_cast<nsWindow*>(aClosure);
  if (self) {
    self->FlushDeferredResize();
  }
}

bool
nsWindow::PrepareNativeResize()
{
  if (!ReallocateSurface() && mScreen &&
      mBounds.width > 0 && mBounds.height > 0) {
    ScheduleDeferredResize(true);
    return false;
  }
  CancelDeferredResize();
  mDirtyRegion.SetEmpty();
  return true;
}

void
nsWindow::ScheduleDeferredResize(bool aRetry)
{
  if (mIsDestroyed || !mWindow || (mFullscreenBorderless && !aRetry)) {
    return;
  }
  // Keep the old surface drawable while memory is tight.
  mResizeRetryDelayMs = aRetry
    ? std::min(4000u, std::max(250u, 2u * mResizeRetryDelayMs)) : 0;
  if (!mLiveResizeTimer) {
    mLiveResizeTimer = do_CreateInstance(NS_TIMER_CONTRACTID);
  }
  if (mLiveResizeTimer) {
    if (NS_SUCCEEDED(mLiveResizeTimer->InitWithFuncCallback(
          LiveResizeTimerCallback, this,
          aRetry ? mResizeRetryDelayMs : kLiveResizeDebounceMs,
          nsITimer::TYPE_ONE_SHOT))) {
      return;
    }
    mLiveResizeTimer->Cancel();
    mLiveResizeTimer = nullptr;
  }
  if (!aRetry) {
    FlushDeferredResize();
  }
}

void
nsWindow::CancelDeferredResize()
{
  mResizeRetryDelayMs = 0;
  if (mLiveResizeTimer) {
    mLiveResizeTimer->Cancel();
  }
}

void
nsWindow::FlushDeferredResize()
{
  if (mIsDestroyed || !mWindow || (mFullscreenBorderless && !mResizeRetryDelayMs)) {
    return;
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);
  if (mBounds.width <= 0 || mBounds.height <= 0) {
    return;
  }

  if (mResizeRetryDelayMs || !mSurface.IsValid() ||
      mSurface.Width() != mBounds.width ||
      mSurface.Height() != mBounds.height) {
    if (!PrepareNativeResize()) {
      return;
    }
    NotifyWindowResized(mBounds.width, mBounds.height);
  }
  if (!mIsDestroyed && mBounds.width > 0 && mBounds.height > 0) {
    Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
  }
}

void
nsWindow::OnMUIShow(struct Window* aWindow, struct Screen* aScreen,
                    int32_t aLeft, int32_t aTop,
                    int32_t aWidth, int32_t aHeight)
{
  if (mIsDestroyed || mFullscreenBorderless) {
    return;
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);
  const bool screenChanged = (mScreen && mScreen != aScreen);
  const bool needsScreenRefresh = (aScreen && (!mScreen || screenChanged));
  const int32_t oldW = mBounds.width;
  const int32_t oldH = mBounds.height;

  mWindow = aWindow;
  mScreen = aScreen;
  mIsShown = true;
  mAreaLeft = aLeft;
  mAreaTop = aTop;
  mAreaWidth = std::max<int32_t>(aWidth, 0);
  mAreaHeight = std::max<int32_t>(aHeight, 0);

  if (mWindow) {
    mBounds.SetRect(mWindow->LeftEdge + mAreaLeft,
                    mWindow->TopEdge + mAreaTop,
                    mAreaWidth, mAreaHeight);
  }

  if (screenChanged || !mSurface.IsValid()) {
    mOverlayProbed = false;
    mOverlayUnavailable = false;
  }

  if (needsScreenRefresh) {
    nsScreenManagerMorphOS::RefreshScreens(aScreen);
  }

  if (screenChanged) {
    CancelDeferredResize();
    InvalidateNativeSnapshot();
    OverlayDetach(true);
    if (mLayerManager) {
      mLayerManager->Destroy();
      mLayerManager = nullptr;
    }
    mSurface.Free();
    mAlphaSurface.Free();
  }

  // Allocate immediately on first show / reopen / screen jump, but leave an
  // already-valid surface intact across live-resize MUIM_Hide -> MUIM_Show so
  // BlitRegionToMUI paints smoothly until the 60 ms resize debounce settles.
  if (!mSurface.IsValid()) {
    ReallocateSurface();
    mPendingShowResized = true;
  }
  ApplyNativeCursor(true);

  if (mBounds.width != oldW || mBounds.height != oldH ||
      !mSurface.IsValid() ||
      mSurface.Width() != mBounds.width ||
      mSurface.Height() != mBounds.height) {
    mPendingShowResized = true;
  }
  mPendingShowNotify = true;
}

void
nsWindow::OnMUIShowNotify()
{
  if (mIsDestroyed || mFullscreenBorderless || !mWindow || !mPendingShowNotify) {
    mPendingShowNotify = false;
    mPendingShowResized = false;
    return;
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);
  const bool resized = mPendingShowResized;
  mPendingShowNotify = false;
  mPendingShowResized = false;
  mIsShown = true;

  // Ensure Gecko leaves minimized state before repainting so tabbrowser
  // reactivates docShellIsActive before the full-window Invalidate() runs.
  const bool wasIconified = (mMuiIconified || mSizeMode == nsSizeMode_Minimized);
  if (wasIconified) {
    mMuiIconified = false;
    mSizeMode = (mSizeModeBeforeMinimize == nsSizeMode_Maximized)
      ? nsSizeMode_Maximized : nsSizeMode_Normal;
    if (!mIsDestroyed && mWidgetListener) {
      mWidgetListener->SizeModeChanged(mSizeMode);
    }
  }

  const nsSizeMode prevSizeMode = mSizeMode;
  const bool wasPendingMaximize = mPendingMaximize;
  mPendingMaximize = false;
  UpdateSizeModeFromNative();
  const bool sizeModeChanged = wasPendingMaximize || (mSizeMode != prevSizeMode);

  if (mWindowType == eWindowType_toplevel && mSizeMode == nsSizeMode_Normal &&
      !mHasFullscreenGeometry && !mMuiIconified) {
    mNormalBounds = mBounds;
    mHasNormalBounds = true;
  }

  const bool surfaceMismatch = !mSurface.IsValid() ||
    mSurface.Width() != mBounds.width || mSurface.Height() != mBounds.height;

  // Debounce live-drag resizes on an already-open window so WindowGPU/GrContext
  // and Gecko reflow run once when dragging pauses instead of on every pixel.
  if (!mIsDestroyed && !wasIconified && !sizeModeChanged &&
      mSurface.IsValid() && surfaceMismatch) {
    ScheduleDeferredResize();
    return;
  }

  if (mIsDestroyed || !PrepareNativeResize()) {
    return;
  }
  if (resized || surfaceMismatch) {
    NotifyWindowResized(mBounds.width, mBounds.height);
  }
  if (!mIsDestroyed && mBounds.width > 0 && mBounds.height > 0) {
    Invalidate(LayoutDeviceIntRect(0, 0, mBounds.width, mBounds.height));
  }
}

void
nsWindow::OnMUIHide()
{
  // Fullscreen borderless swap hides mMuiWindow after setting
  // mFullscreenBorderless; leave the live fullscreen window/surface intact.
  if (mFullscreenBorderless) {
    return;
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);

  // Roll up non-MUI Intuition popups while mWindow/mScreen are still valid so
  // no visitor popups strand an Ambient/public screen close or Jump-to-Screen.
  if (!mIsDestroyed) {
    UpdateMouseInside(false, mLastMousePoint);
    CheckForRollup(LayoutDeviceIntPoint(0, 0), true);
  }

  // MUI calls MUIM_Hide -> MUIM_Show on every live-resize frame without
  // MUIM_Cleanup: detach the window-bound VLayer and drop mWindow, but keep
  // mLayerManager, mSurface, and mScreen alive until OnMUICleanup().
  OverlayDetach(true);
  mOverlayProbed = false;
  mOverlayUnavailable = false;
  mPendingBlitRegion.SetEmpty();
  mHasPendingBlit = false;
  mWindow = nullptr;
}

void
nsWindow::OnMUICleanup()
{
  if (mFullscreenBorderless) {
    return;
  }

  CancelDeferredResize();
  InvalidateNativeSnapshot();
  OverlayDetach(true);
  if (mLayerManager) {
    mLayerManager->Destroy();
    mLayerManager = nullptr;
  }
  mOverlayProbed = false;
  mOverlayUnavailable = false;
  mSurface.Free();
  mAlphaSurface.Free();
  mDirtyRegion.SetEmpty();
  mPendingBlitRegion.SetEmpty();
  mHasPendingBlit = false;
  mPendingShowNotify = false;
  mPendingShowResized = false;
  mWindow = nullptr;
  mScreen = nullptr;
}

void
nsWindow::OnMUIResized(int32_t aLeft, int32_t aTop,
                       int32_t aWidth, int32_t aHeight)
{
  if (mIsDestroyed || !mWindow || mFullscreenBorderless) {
    return;
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);
  mAreaLeft = aLeft;
  mAreaTop = aTop;
  mAreaWidth = std::max<int32_t>(aWidth, 0);
  mAreaHeight = std::max<int32_t>(aHeight, 0);

  const nsSizeMode prevSizeMode = mSizeMode;
  const bool wasPendingMaximize = mPendingMaximize;
  mPendingMaximize = false;
  UpdateSizeModeFromNative();
  const bool sizeModeChanged = wasPendingMaximize || (mSizeMode != prevSizeMode);

  const int32_t x = mWindow->LeftEdge + mAreaLeft;
  const int32_t y = mWindow->TopEdge + mAreaTop;
  const bool sizeChanged = (mAreaWidth != mBounds.width ||
                            mAreaHeight != mBounds.height);
  const bool posChanged = (x != mBounds.x || y != mBounds.y);

  mBounds.SetRect(x, y, mAreaWidth, mAreaHeight);
  if (mWindowType == eWindowType_toplevel && mSizeMode == nsSizeMode_Normal &&
      !mHasFullscreenGeometry && !mMuiIconified) {
    mNormalBounds = mBounds;
    mHasNormalBounds = true;
  }

  if (posChanged && mWidgetListener) {
    mWidgetListener->WindowMoved(this, mBounds.x, mBounds.y);
  }

  const bool surfaceMismatch = !mSurface.IsValid() ||
    mSurface.Width() != mBounds.width || mSurface.Height() != mBounds.height;

  if ((sizeChanged || surfaceMismatch) && !mIsDestroyed) {
    if (mSurface.IsValid() && surfaceMismatch && !sizeModeChanged) {
      ScheduleDeferredResize();
      return;
    }
    if (!PrepareNativeResize()) {
      return;
    }
    NotifyWindowResized(mAreaWidth, mAreaHeight);
    if (!mIsDestroyed && mAreaWidth > 0 && mAreaHeight > 0) {
      Invalidate(LayoutDeviceIntRect(0, 0, mAreaWidth, mAreaHeight));
    }
  }
}

void
nsWindow::OnMUIChangeWindow(int32_t aLeft, int32_t aTop,
                            int32_t aWidth, int32_t aHeight)
{
  if (mIsDestroyed || !mWindow || mFullscreenBorderless) {
    return;
  }

  if (aWidth != mBounds.width || aHeight != mBounds.height ||
      aLeft != mAreaLeft || aTop != mAreaTop) {
    OnMUIResized(aLeft, aTop, aWidth, aHeight);
    return;
  }

  UpdateSizeModeFromNative();
  const int32_t x = mWindow->LeftEdge + mAreaLeft;
  const int32_t y = mWindow->TopEdge + mAreaTop;
  if (!mIsDestroyed && (x != mBounds.x || y != mBounds.y)) {
    mBounds.x = x;
    mBounds.y = y;
    if (mWindowType == eWindowType_toplevel && mSizeMode == nsSizeMode_Normal &&
        !mHasFullscreenGeometry && !mMuiIconified) {
      mNormalBounds = mBounds;
      mHasNormalBounds = true;
    }
    if (mWidgetListener) {
      mWidgetListener->WindowMoved(this, mBounds.x, mBounds.y);
    }
  }
}

void
nsWindow::OnMUIDraw(struct RastPort* aRastPort,
                    int32_t aLeft, int32_t aTop,
                    int32_t aWidth, int32_t aHeight,
                    bool aFullObject)
{
  if (mIsDestroyed || !mWindow || mFullscreenBorderless ||
      !mSurface.IsValid() || !aRastPort) {
    mHasPendingBlit = false;
    mPendingBlitRegion.SetEmpty();
    return;
  }

  LayoutDeviceIntRegion region;
  bool needsUpload = false;
  if (!aFullObject && mHasPendingBlit) {
    region = mPendingBlitRegion;
    mPendingBlitRegion.SetEmpty();
    mHasPendingBlit = false;
    needsUpload = true;
  } else {
    mPendingBlitRegion.SetEmpty();
    mHasPendingBlit = false;
    region = LayoutDeviceIntRegion(
      LayoutDeviceIntRect(0, 0, mSurface.Width(), mSurface.Height()));
    needsUpload = !mNativeSnapshotCurrent;
  }

  if (region.IsEmpty()) {
    return;
  }

  BlitRegionToMUI(aRastPort, aLeft, aTop, aWidth, aHeight, region, needsUpload);
}

void
nsWindow::OnMUICloseRequest()
{
  if (mIsDestroyed || !mEnabled || mWindowType == eWindowType_invisible) {
    return;
  }
  RefPtr<nsWindow> kungFuDeathGrip(this);
  if (mWidgetListener) {
    mWidgetListener->RequestWindowClose(this);
  }
}

void
nsWindow::OnMUIActivate(bool aActive)
{
  if (mIsDestroyed || mFullscreenBorderless) {
    return;
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);
  if (!mEnabled) {
    if (aActive) {
      for (nsWindow* window = sWindowList; window; window = window->mNextWindow) {
        if (!window->mIsModal || !window->mEnabled || !window->mWindow ||
            !window->mIsShown || window->mIsDestroyed) {
          continue;
        }
        for (nsIWidget* parent = window->GetParent(); parent;
             parent = parent->GetParent()) {
          if (parent == this) {
            WindowToFront(window->mWindow);
            ActivateWindow(window->mWindow);
            return;
          }
        }
      }
    }
    return;
  }

  if (aActive) {
    if (mWidgetListener) {
      mWidgetListener->WindowActivated();
    }
    if (!mIsDestroyed && mEnabled) {
      CheckPointerInside();
    }
  } else {
    UpdateMouseInside(false, mLastMousePoint);
    if (!mIsDestroyed && mWindow) {
      CheckForRollup(LayoutDeviceIntPoint(0, 0), true);
    }
    if (!mIsDestroyed && mWidgetListener) {
      mWidgetListener->WindowDeactivated();
    }
  }
}

/* static */ void
nsWindow::OnMUIIconifiedChanged(bool aIconified)
{
  AutoTArray<RefPtr<nsWindow>, 4> windows;
  for (nsWindow* win = sWindowList; win; win = win->mNextWindow) {
    if (!win->mIsDestroyed && win->mMuiWindow &&
        win->mWindowType == eWindowType_toplevel) {
      windows.AppendElement(win);
    }
  }

  for (size_t i = 0; i < windows.Length(); ++i) {
    RefPtr<nsWindow> win = windows[i];
    if (win->mIsDestroyed) {
      continue;
    }
    if (aIconified) {
      if (win->mMuiIconified && win->mSizeMode == nsSizeMode_Minimized) {
        continue;
      }
      if (win->mFullscreenBorderless) {
        win->MakeFullScreen(false);
        if (win->mIsDestroyed) {
          continue;
        }
      }
      if (win->mSizeMode != nsSizeMode_Minimized) {
        win->mSizeModeBeforeMinimize = win->mSizeMode;
      }
      win->mSizeMode = nsSizeMode_Minimized;
      win->mMuiIconified = true;
      win->UpdateMouseInside(false, win->mLastMousePoint);
      win->CheckForRollup(LayoutDeviceIntPoint(0, 0), true);
      if (!win->mIsDestroyed && win->mWidgetListener) {
        win->mWidgetListener->SizeModeChanged(nsSizeMode_Minimized);
      }
    } else {
      const bool wasMinimized =
        win->mMuiIconified || (win->mSizeMode == nsSizeMode_Minimized);
      win->mIsShown = true;
      win->mMuiIconified = false;
      if (wasMinimized) {
        win->mSizeMode = (win->mSizeModeBeforeMinimize == nsSizeMode_Maximized)
          ? nsSizeMode_Maximized : nsSizeMode_Normal;
      }
      if (!win->mSurface.IsValid() && win->mWindow && win->mScreen) {
        win->PrepareNativeResize();
      }
      if (win->mWindow) {
        if (win->mWindow->WScreen) {
          ScreenToFront(win->mWindow->WScreen);
        }
        WindowToFront(win->mWindow);
        ActivateWindow(win->mWindow);
      }
      if (wasMinimized && !win->mIsDestroyed && win->mWidgetListener) {
        win->mWidgetListener->SizeModeChanged(win->mSizeMode);
      }
      if (!win->mIsDestroyed && win->mBounds.width > 0 &&
          win->mBounds.height > 0) {
        win->Invalidate(
          LayoutDeviceIntRect(0, 0, win->mBounds.width, win->mBounds.height));
      }
    }
  }
}

void
nsWindow::Paint(const LayoutDeviceIntRegion& aRegion)
{
  /* Phase 2a's upload skip is a property of the frame that was just painted:
   * the layer tree has to say so during this paint (OverlayPresent).  A paint
   * that presents no plane at all must upload the full damage, never inherit
   * the previous frame's "the key rect is covered". */
  mOverlayExcludeKey = false;
  mOverlayAsked = false;
  // For the check after PaintWindow: whether the bitmap held the key on all of
  // the plane's rect before this paint.
  const bool wasLive = mOverlayLive;
  const IntRect destBefore = mOverlayDest;
  /* A paint over the plane's rect decides again what shows there (the CPU
   * path, something opaque on top, a hidden layer): only a present in this
   * paint makes the plane live for pushed frames again. */
  if (mOverlayLive &&
      aRegion.Intersects(LayoutDeviceIntRect::FromUnknownRect(mOverlayDest))) {
    mOverlayLive = false;
  }

  /* Popups are created at 1x1 and resized by their first reflow.  The
   * retained BasicLayerManager still holds the empty 1x1 layer tree, so
   * PresShell::Paint() finishes the next transaction as an "empty
   * transaction" and the tooltip stays an unpainted (black) rectangle.
   * Popups are tiny and short lived: rebuild their layer tree on every
   * paint so the display list is always built from the current frame. */
  if (mWindowType == eWindowType_popup && mLayerManager) {
    mLayerManager->Destroy();
    mLayerManager = nullptr;
  }

  if (mIsDestroyed || !mSurface.IsValid()) {
    MorphOSTrace("paint: bail destroyed=%d win=%d surf=%d", (int)mIsDestroyed,
                 mWindow ? 1 : 0, (int)mSurface.IsValid());
    return;
  }

  LayoutDeviceIntRegion region;
  {
    /* The damage a paint is asked to cover: the region copy, the clip to the
     * window and the empty test.  Bracketed because it was never measured on
     * its own and the ~46 ms residue had to be excluded from it. */
    AutoPaintWall damage(sDamageWall);
    region = aRegion;
    const int32_t clipW = std::min<int32_t>(mBounds.width, mSurface.Width());
    const int32_t clipH = std::min<int32_t>(mBounds.height, mSurface.Height());
    region.And(region, LayoutDeviceIntRect(0, 0, clipW, clipH));
  }
  if (region.IsEmpty()) {
    MorphOSTrace("paint: empty region after clip (bounds %dx%d)", (int)mBounds.width,
                 (int)mBounds.height);
    return;
  }

  nsIWidgetListener* listener = GetListener();
  if (!listener) {
    MorphOSTrace("paint: no listener");
    return;
  }

  // One paint: covers PaintWindow, EndRemoteDrawingInRegion (and the overlay
  // copy it runs) and the BlitRegion below.  The early returns above are not
  // paints.
  AutoPaintWall paint(sPaintWall);
  // Same bracket, CPU side: the difference against paintWallNs is time the
  // task spent inside Paint without being on a CPU.
  AutoCpuBracket paintCpu;
  if (PaintWallEnabled()) {
    PaintWallGeometry(mBounds.width, mBounds.height);
    /* What the raster and the blit below are asked to cover, once per paint and
     * only for paints that are counted in paintCalls.  regionPixels/paintCalls
     * against the client area is the counter that says whether the damage is
     * client-sized (a port-side full-window Invalidate) or the video-sized
     * region Gecko should be sending. */
    PaintWallRegion(region);
  }

  RefPtr<nsWindow> kungFuDeathGrip(this);

  listener->WillPaintWindow(this);
  listener = GetListener();
  if (!listener || mIsDestroyed) {
    return;
  }

  BufferMode bufferMode = BufferMode::BUFFER_NONE;
  RefPtr<DrawTarget> dt;
  {
    /* The surface lock is where a paint waits for the previous frame's blitter
     * to drain, so it is timed apart from the raster.  The closing clock read
     * lands inside the surface's bitmap lock; it is a timer read and not a
     * call into the surface, and one per paint is what the bucket pays. */
    AutoPaintWall lockSurf(sLockSurfWall);
    MorphOSGPUCallLine("present: paint %dx%d, region %dx%d", (int)mBounds.width,
                       (int)mBounds.height, region.GetBounds().width,
                       region.GetBounds().height);
    dt = StartRemoteDrawingInRegion(region, &bufferMode);
  }
  if (!dt) {
    MorphOSTrace("paint: no draw target (surface lock failed)");
    return;
  }
  if (TracePaintEnabled()) {
    MorphOSTrace("paint: %dx%d region %d,%d %dx%d", (int)mBounds.width,
                 (int)mBounds.height, region.GetBounds().x, region.GetBounds().y,
                 region.GetBounds().width, region.GetBounds().height);
  }

  {
    /* The raster proper: the clear for a transparent target, the clip, the
     * layer paint and the flush that ends it.  EndRemoteDrawingInRegion also
     * unlocks the surface, so the unlock is inside this bucket. */
    AutoPaintWall raster(sRasterWall);
    if (mIsTransparent) {
      // A retained transparent target must not accumulate old translucent edges.
      // Damage is in device coordinates, independent of the saved Cairo matrix.
      const Matrix transform = dt->GetTransform();
      dt->SetTransform(Matrix());
      for (auto iter = region.RectIter(); !iter.Done(); iter.Next()) {
        const LayoutDeviceIntRect& rect = iter.Get();
        dt->ClearRect(Rect(rect.x, rect.y, rect.width, rect.height));
      }
      dt->SetTransform(transform);
    }
    gfxUtils::ClipToRegion(dt, region.ToUnknownRegion());

    {
      RefPtr<gfxContext> ctx = gfxContext::CreatePreservingTransformOrNull(dt);
      if (ctx) {
        AutoLayerManagerSetup setupLayerManager(this, ctx, bufferMode);
        listener->PaintWindow(this, region);
        /* A present keys only region & dest (the key fill is clipped to the
         * region), and outside it dest may still hold a frame the CPU path
         * painted.  Live needs the key on all of dest: this paint covered it,
         * or the plane was already live at the same dest.  region and
         * mOverlayDest are both client device pixels of this window. */
        if (mOverlayLive &&
            !region.Contains(LayoutDeviceIntRect::FromUnknownRect(mOverlayDest)) &&
            !(wasLive && destBefore.IsEqualEdges(mOverlayDest))) {
          mOverlayLive = false;
        }
        /* No layer owns the plane and none asked for it in this paint: its
         * video is gone (tab closed or switched away, scrolled out), so the
         * handle goes and other programs can have the plane.  A layer rebuilt
         * by a reframe asks in this same paint and keeps it.  Unowned means
         * detached, so nothing is invalidated here. */
        if (mOverlay && !mOverlayOwner && !mOverlayAsked) {
          OverlayDetach(true);
        }
      }
    }
    MorphOSGPUCallLine("present: layers painted (WebGL readbacks are before this)");

    dt->PopClip();
    EndRemoteDrawingInRegion(dt, region);
  }

  listener = GetListener();
  if (listener) {
    listener->DidPaintWindow();
  }

  if (!mIsDestroyed) {
    BlitRegion(region);
  }
}
