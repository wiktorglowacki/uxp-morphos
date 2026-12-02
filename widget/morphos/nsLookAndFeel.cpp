/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsLookAndFeel.h"
#include "MorphOSMUI.h"
#include "nsStyleConsts.h"

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE.
#include <proto/exec.h>
#include <proto/intuition.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <intuition/iobsolete.h>
#include <intuition/diattr.h>

namespace {

bool
SystemPenColor(struct DrawInfo* aDrawInfo, ULONG aPen, nscolor& aResult)
{
  // GetDrawInfoAttr() returns the colour of a system pen as 0xXXRRGGBB and
  // also answers for a null DrawInfo (the Intuition defaults).  The plan's
  // screen->DrawInfo->dri_Pens[] + GetRGB32 does not exist in this SDK: v50
  // keeps DrawInfo behind GetScreenDrawInfo() and deprecates the pens array
  // (intuition/diattr.h).
  // Despite the SDK's errorPtr name, this is TRUE when the query succeeds.
  IPTR success = 0;
  ULONG color = GetDrawInfoAttr(aDrawInfo, GDIA_Color | aPen, &success);
  if (!success) {
    return false;
  }

  aResult = NS_RGB((color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF);
  return true;
}

nscolor
Midpoint(nscolor aA, nscolor aB)
{
  return NS_RGB((NS_GET_R(aA) + NS_GET_R(aB)) / 2,
                (NS_GET_G(aA) + NS_GET_G(aB)) / 2,
                (NS_GET_B(aA) + NS_GET_B(aB)) / 2);
}

} // namespace

// The MorphOS LookAndFeel.  There is no native theme in widget/morphos, so
// the CSS system colours are all that is drawn: colours come from the
// screen's DrawInfo pens, the few metrics that have a MorphOS answer are
// given, and every other ID is listed with the reason it is left to the XP
// layer's built-in defaults or to the caller's fallback.  The ui.* override
// prefs are checked by the XP layer before any of this.
// Every FontID gets the same font (GetFontImpl).

nsLookAndFeel::nsLookAndFeel()
    : nsXPLookAndFeel()
{
}

nsLookAndFeel::~nsLookAndFeel()
{
}

nsresult
nsLookAndFeel::NativeGetColor(ColorID aID, nscolor &aResult)
{
  ULONG pen;
  // A second pen to average with |pen|, and whether the result has to be told
  // apart from the text and background pens (disabled text).
  ULONG mixPen = ~0UL;
  bool mustDifferFromTextAndBackground = false;
  switch (aID) {
    case eColorID_WindowBackground:
    case eColorID_WidgetBackground:
    case eColorID__moz_dialog:
    case eColorID_buttonface:
    case eColorID_threedface:
    case eColorID_menu:
    // Unselected fields use the neutral control colour, not the fill accent.
    case eColorID_TextBackground:
    case eColorID__moz_field:
    case eColorID_infobackground:
      pen = DRIPEN_BACKGROUND;
      break;

    case eColorID_WindowForeground:
    case eColorID_WidgetForeground:
    case eColorID__moz_dialogtext:
    case eColorID_buttontext:
    case eColorID_menutext:
    case eColorID_TextForeground:
    case eColorID__moz_fieldtext:
    case eColorID_infotext:
      pen = DRIPEN_TEXT;
      break;

    // Filled selections use the matching native fill and fill-text pens.
    case eColorID_TextSelectBackground:
    case eColorID_highlight:
    case eColorID__moz_menuhover:
      pen = DRIPEN_FILL;
      break;
    case eColorID_TextSelectForeground:
    case eColorID_highlighttext:
    case eColorID__moz_menuhovertext:
    case eColorID__moz_menubarhovertext:
      pen = DRIPEN_FILLTEXT;
      break;

    // The soft edge of a bevel, and what theme CSS draws separators, toolbar
    // edges, splitters and field borders with.  The shadow pen is the hard
    // outer line of a MUI frame (pure black on a default screen): with it
    // every one of those is a black rule.  The half-shadow pen is the one MUI
    // draws such lines with.
    case eColorID_threedshadow:
    case eColorID_Widget3DShadow:
      pen = DRIPEN_HALFSHADOW;
      break;
    // Disabled text must read as grey: the half-shadow pen, unless a screen
    // makes that the text or the background colour; then their midpoint.
    case eColorID_graytext:
      pen = DRIPEN_HALFSHADOW;
      mustDifferFromTextAndBackground = true;
      break;
    case eColorID_threedhighlight:
    case eColorID_Widget3DHighlight:
      pen = DRIPEN_SHINE;
      break;
    case eColorID_threedlightshadow:
      pen = DRIPEN_HALFSHINE;
      break;
    case eColorID_threeddarkshadow:
      pen = DRIPEN_DETAIL;
      break;

    // --- Additions for IDs that used to fail.  A system colour that fails
    // makes the CSS declaration that names it invalid, so the element keeps
    // whatever is below it in the cascade (often nothing).

    // The selected row of a list box and of an open drop-down
    // (forms.css: option:checked, both !important), and the selected row of
    // an unfocused XUL tree or list.  MUI lists draw the active entry with
    // the fill pens whether or not the list has the focus.
    case eColorID__moz_html_cellhighlight:
    case eColorID__moz_cellhighlight:
    case eColorID_WidgetSelectBackground:
    case eColorID__moz_dragtargetzone:
    // Classic Intuition draws the active window's title bar and border with
    // the fill pen.
    case eColorID_activecaption:
      pen = DRIPEN_FILL;
      break;
    case eColorID__moz_html_cellhighlighttext:
    case eColorID__moz_cellhighlighttext:
    case eColorID_WidgetSelectForeground:
    case eColorID_captiontext:
      pen = DRIPEN_FILLTEXT;
      break;

    // <select> (forms.css) looks like a text field; a MUI button has no
    // hover state, so the hover colours equal buttonface/buttontext.  The
    // CSS2 names follow the names that are already mapped above: window is
    // -moz-field, the workspace, the desktop and an inactive title bar are
    // plain background, tree rows do not alternate.
    case eColorID__moz_combobox:
    case eColorID__moz_buttonhoverface:
    case eColorID_window:
    case eColorID_appworkspace:
    case eColorID_background:
    case eColorID_inactiveborder:
    case eColorID_inactivecaption:
    case eColorID_scrollbar:
    case eColorID__moz_eventreerow:
    case eColorID__moz_oddtreerow:
      pen = DRIPEN_BACKGROUND;
      break;
    case eColorID__moz_comboboxtext:
    case eColorID__moz_buttonhovertext:
    case eColorID_windowtext:
    case eColorID_inactivecaptiontext:
    case eColorID__moz_menubartext:
      pen = DRIPEN_TEXT;
      break;

    case eColorID_buttonhighlight:   // = threedhighlight
      pen = DRIPEN_SHINE;
      break;
    case eColorID_buttonshadow:      // = threedshadow
      pen = DRIPEN_HALFSHADOW;
      break;
    case eColorID_windowframe:       // the hard outer line
      pen = DRIPEN_SHADOW;
      break;
    // Themes use ActiveBorder as a general separator colour, so it must
    // differ from the background but not shout: not the fill pen.
    case eColorID_activeborder:
      pen = DRIPEN_HALFSHADOW;
      break;
    // The ring of the default button: darker than the button's own edge
    // (buttonshadow), not a black box around it.
    case eColorID__moz_buttondefault:
      pen = DRIPEN_HALFSHADOW;
      mixPen = DRIPEN_SHADOW;
      break;

    // Not screen pens.
    // The underline of a misspelled word needs all three of this colour,
    // eIntID_SpellCheckerUnderlineStyle and
    // eFloatID_SpellCheckerUnderlineRelativeSize: nsTextPaintStyle reads a
    // failed lookup as style none and size 0 and then draws nothing.
    case eColorID_SpellCheckerUnderline:
      aResult = NS_RGB(0xff, 0, 0);
      return NS_OK;
    // The system has no link colour; this is the default of widget/gtk.
    case eColorID__moz_nativehyperlinktext:
      aResult = NS_RGB(0x00, 0x00, 0xEE);
      return NS_OK;

    // --- Deliberately not available.

    // Answered by nsXPLookAndFeel::GetColorImpl before it asks here.
    case eColorID_TextSelectBackgroundDisabled:
    case eColorID_TextSelectBackgroundAttention:
    case eColorID_TextHighlightBackground:
    case eColorID_TextHighlightForeground:
    // Mac only: the selection foreground when TextSelectForeground is
    // NS_DONT_CHANGE_COLOR, which it never is here.
    case eColorID_TextSelectForegroundCustom:
    // IME composition styles: widget/morphos dispatches no composition
    // events, so nothing ever has these selection types.  When it does, give
    // them the widget/gtk values together with the four
    // eIntID_IME*UnderlineStyle and eFloatID_IMEUnderlineRelativeSize.
    case eColorID_IMERawInputBackground:
    case eColorID_IMERawInputForeground:
    case eColorID_IMERawInputUnderline:
    case eColorID_IMESelectedRawTextBackground:
    case eColorID_IMESelectedRawTextForeground:
    case eColorID_IMESelectedRawTextUnderline:
    case eColorID_IMEConvertedTextBackground:
    case eColorID_IMEConvertedTextForeground:
    case eColorID_IMEConvertedTextUnderline:
    case eColorID_IMESelectedConvertedTextBackground:
    case eColorID_IMESelectedConvertedTextForeground:
    case eColorID_IMESelectedConvertedTextUnderline:
    // Colours of other platforms' native themes; only their theme CSS names
    // them.
    case eColorID__moz_mac_buttonactivetext:
    case eColorID__moz_mac_chrome_active:
    case eColorID__moz_mac_chrome_inactive:
    case eColorID__moz_mac_defaultbuttontext:
    case eColorID__moz_mac_focusring:
    case eColorID__moz_mac_menuselect:
    case eColorID__moz_mac_menushadow:
    case eColorID__moz_mac_menutextdisable:
    case eColorID__moz_mac_menutextselect:
    case eColorID__moz_mac_disabledtoolbartext:
    case eColorID__moz_mac_secondaryhighlight:
    case eColorID__moz_win_accentcolor:
    case eColorID__moz_win_accentcolortext:
    case eColorID__moz_win_mediatext:
    case eColorID__moz_win_communicationstext:
    case eColorID__moz_gtk_info_bar_text:
    // eColorID_Accent does not exist in this tree; nothing to map.
    default:
      return NS_ERROR_NOT_IMPLEMENTED;
  }

  struct Screen* screen = LockPubScreen(nullptr);
  if (!screen) {
    return NS_ERROR_NOT_IMPLEMENTED;
  }

  struct DrawInfo* drawInfo = GetScreenDrawInfo(screen);
  bool resolved = drawInfo && SystemPenColor(drawInfo, pen, aResult);
  nscolor other, text, background;
  if (resolved && mixPen != ~0UL && SystemPenColor(drawInfo, mixPen, other)) {
    aResult = Midpoint(aResult, other);
  }
  if (resolved && mustDifferFromTextAndBackground &&
      SystemPenColor(drawInfo, DRIPEN_TEXT, text) &&
      SystemPenColor(drawInfo, DRIPEN_BACKGROUND, background) &&
      (aResult == text || aResult == background)) {
    aResult = Midpoint(text, background);
  }
  if (drawInfo) {
    FreeScreenDrawInfo(screen, drawInfo);
  }
  UnlockPubScreen(nullptr, screen);

  return resolved ? NS_OK : NS_ERROR_NOT_IMPLEMENTED;
}

nsresult
nsLookAndFeel::GetIntImpl(IntID aID, int32_t &aResult)
{
  // Override prefs are checked first, as on every other platform.
  nsresult rv = nsXPLookAndFeel::GetIntImpl(aID, aResult);
  if (NS_SUCCEEDED(rv)) {
    return rv;
  }

  switch (aID) {
    // The one arrow style this port has: an arrow at each end.  This is not
    // cosmetic -- layout/style reads it once at startup into the
    // :-moz-system-metric() atoms, and toolkit/content/minimal-xul.css hides a
    // scrollbarbutton whose atom is missing, so without this every arrow button
    // in page content disappears.
    case eIntID_ScrollArrowStyle:
      aResult = eScrollArrowStyle_Single;
      return NS_OK;
    // MUI scrollbars have a proportional thumb (its length is the visible
    // fraction of the page); minimal-xul.css gives the thumb -moz-box-flex: 1
    // on this metric and xul.css relies on it for the thumb's range.
    case eIntID_ScrollSliderStyle:
      aResult = eScrollThumbStyle_Proportional;
      return NS_OK;
    case eIntID_SpellCheckerUnderlineStyle:
      aResult = NS_STYLE_TEXT_DECORATION_STYLE_WAVY;
      return NS_OK;
    // CSS pixels between the pointer and the corner of a context menu.  With
    // 0 the first item is under the pointer and the button release that
    // follows the press can choose it.  2 is the value of Windows and GTK.
    case eIntID_ContextMenuOffsetVertical:
    case eIntID_ContextMenuOffsetHorizontal:
      aResult = 2;
      return NS_OK;
    // Moving into a text field with the keyboard selects its text, as with
    // GTK's default setting and on Windows.
    case eIntID_SelectTextfieldsOnKeyFocus:
      aResult = 1;
      return NS_OK;
    case eIntID_ColorPickerAvailable:
      aResult = mozilla::widget::MorphOSMUI::IsActive() ? 1 : 0;
      return NS_OK;

    // --- Deliberately not available.

    // The callers' own defaults are what this port runs with and they are
    // fine: caret blink 500 ms and width 1px, no caret in a selection,
    // submenu delay 300 ms, tooltip delay 500 ms, drag threshold 5px.
    case eIntID_CaretBlinkTime:
    case eIntID_CaretWidth:
    case eIntID_ShowCaretDuringSelection:
    case eIntID_SubmenuDelay:
    case eIntID_TooltipDelay:
    case eIntID_DragThresholdX:
    case eIntID_DragThresholdY:
    // Off/0 is the right answer and it is what a failure gives the caller:
    // no overlay scrollbars and no fade, a click in the trough pages instead
    // of jumping, popups stay inside the screen's work area, disabled menu
    // items can be reached with the keyboard, chosen items do not blink, no
    // menu-bar dragging, no swipe animation, no touch screen, no home
    // button, no accessibility theme.
    case eIntID_UseOverlayScrollbars:
    case eIntID_AllowOverlayScrollbarsOverlap:
    case eIntID_ShowHideScrollbars:
    case eIntID_ScrollbarDisplayOnMouseMove:
    case eIntID_ScrollbarFadeBeginDelay:
    case eIntID_ScrollbarFadeDuration:
    case eIntID_ScrollToClick:
    case eIntID_MenusCanOverlapOSBar:
    case eIntID_SkipNavigatingDisabledMenuItem:
    case eIntID_ChosenMenuItemsShouldBlink:
    case eIntID_MenuBarDrag:
    case eIntID_SwipeAnimationEnabled:
    case eIntID_TouchEnabled:
    case eIntID_PhysicalHomeButton:
    case eIntID_UseAccessibilityTheme:
    // Answered by nsXPLookAndFeel::GetIntImpl above.
    case eIntID_ScrollButtonLeftMouseButtonAction:
    case eIntID_ScrollButtonMiddleMouseButtonAction:
    case eIntID_ScrollButtonRightMouseButtonAction:
    // 0 from the callers, kept: a XUL tree does not open a container or
    // scroll while something is dragged over it (a delay of 0 starts no
    // timer); a held scrollbar button stops repeating when the pointer
    // leaves it, as on Windows; alert notifications use the callers' default
    // corner.  The Tab focus model comes from the accessibility.tabfocus
    // pref.
    case eIntID_TreeOpenDelay:
    case eIntID_TreeCloseDelay:
    case eIntID_TreeLazyScrollDelay:
    case eIntID_TreeScrollDelay:
    case eIntID_TreeScrollLinesMax:
    case eIntID_ScrollbarButtonAutoRepeatBehavior:
    case eIntID_TabFocusModel:
    case eIntID_AlertNotificationOrigin:
    // No composition events; see the IME colours.
    case eIntID_IMERawInputUnderlineStyle:
    case eIntID_IMESelectedRawTextUnderlineStyle:
    case eIntID_IMEConvertedTextUnderlineStyle:
    case eIntID_IMESelectedConvertedTextUnderline:
    // Other platforms' themes and versions (media queries that must not
    // match here).
    case eIntID_WindowsAccentColorApplies:
    case eIntID_WindowsAccentColorIsDark:
    case eIntID_WindowsDefaultTheme:
    case eIntID_DWMCompositor:
    case eIntID_WindowsClassic:
    case eIntID_WindowsGlass:
    case eIntID_WindowsThemeIdentifier:
    case eIntID_OperatingSystemVersionIdentifier:
    case eIntID_MacGraphiteTheme:
    case eIntID_MacLionTheme:
    case eIntID_MacYosemiteTheme:
    case eIntID_MacTigerTheme:
    default:
      return NS_ERROR_NOT_AVAILABLE;
  }
}

nsresult
nsLookAndFeel::GetFloatImpl(FloatID aID, float &aResult)
{
  // Override prefs are checked first, as on every other platform.
  nsresult rv = nsXPLookAndFeel::GetFloatImpl(aID, aResult);
  if (NS_SUCCEEDED(rv)) {
    return rv;
  }

  switch (aID) {
    case eFloatID_SpellCheckerUnderlineRelativeSize:
      aResult = 1.0f;
      return NS_OK;
    // No composition events; see the IME colours.
    case eFloatID_IMEUnderlineRelativeSize:
    // The caret is eIntID_CaretWidth wide (the caller's 1px); no part of its
    // width depends on the font height.
    case eFloatID_CaretAspectRatio:
    default:
      return NS_ERROR_NOT_AVAILABLE;
  }
}

bool
nsLookAndFeel::GetFontImpl(FontID aID, nsString& aName,
                           gfxFontStyle& aStyle,
                           float aDevPixPerCSSPixel)
{
  /* DejaVu is in the MorphOS base system and all.js already maps the
   * x-western generics to it under XP_MORPHOS (see the font.name.* prefs).
   * Refine per FontID later. */
  aName.AssignLiteral("DejaVu Sans");
  aStyle.style = NS_FONT_STYLE_NORMAL;
  aStyle.weight = NS_FONT_WEIGHT_NORMAL;
  aStyle.stretch = NS_FONT_STRETCH_NORMAL;
  aStyle.size = 12.0f;
  aStyle.systemFont = true;
  return true;
}
