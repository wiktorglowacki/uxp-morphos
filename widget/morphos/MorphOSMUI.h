/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef MorphOSMUI_h__
#define MorphOSMUI_h__

#include <stdint.h>

#include "nsString.h"
#include "nsTArray.h"

struct RastPort;
struct Screen;
struct Window;
class nsWindow;

namespace mozilla {
namespace widget {

// All MUI SDK headers stay isolated in MorphOSMUI.cpp so MUI macros never
// leak into Gecko translation units.
struct MorphOSMUIWindowConfig
{
  nsWindow* owner = nullptr;
  const char* title = "";
  uint32_t windowID = 0;
  void* refWindow = nullptr;
  int32_t left = 0;
  int32_t top = 0;
  int32_t width = 900;
  int32_t height = 700;
  int32_t minWidth = 160;
  int32_t minHeight = 120;
  bool closeGadget = true;
  bool depthGadget = true;
  bool dragBar = true;
  bool sizeGadget = true;
  bool appWindow = false;
  bool hasInitialPos = false;
  bool disableCloseKey = false;
};

struct MorphOSMUIRexxCommand
{
  enum class Kind : uint8_t {
    OpenURL,
    Show,
  };
  Kind kind = Kind::Show;
  nsCString url;
  bool newWindow = false;
};

struct MorphOSMUIEventCallbacks
{
  void (*onQuit)() = nullptr;
  void (*onIconifiedChanged)(bool aIconified) = nullptr;
  void (*onSignalsInvalidated)() = nullptr;
};

struct MorphOSMUIMenuItem
{
  enum class Kind : uint8_t {
    Item,
    Separator,
    Submenu,
  };
  Kind kind = Kind::Item;
  nsCString label;
  nsCString shortcut;
  uint32_t returnID = 0;
  bool commandString = true;
  bool enabled = true;
  bool checkit = false;
  bool toggle = false;
  bool checked = false;
  nsTArray<MorphOSMUIMenuItem> children;
};

struct MorphOSMUITopMenu
{
  nsCString title;
  bool enabled = true;
  nsTArray<MorphOSMUIMenuItem> items;
};

struct MorphOSMUIModalConfig
{
  void* refWindow = nullptr;
  nsCString title;
  nsCString body;
  int32_t initialRGB = -1;

  // Optional 1 or 2 text inputs (Prompt / PromptPassword / PromptUsernameAndPassword).
  bool hasInput1 = false;
  nsCString inputLabel1;
  nsCString inputValue1;
  bool inputSecret1 = false;

  bool hasInput2 = false;
  nsCString inputLabel2;
  nsCString inputValue2;
  bool inputSecret2 = false;

  // Optional Select list (nsIPromptService::Select).
  bool hasSelect = false;
  nsTArray<nsCString> selectItems;

  // Optional checkbox (AlertCheck / ConfirmCheck / ConfirmEx / Prompt*).
  bool hasCheck = false;
  nsCString checkLabel;
  bool checkInitial = false;

  // Equal-width buttons laid out left-to-right (Positive lower-left, Cancel
  // lower-right). Underscore marks a MUI keyboard mnemonic (e.g. "_OK").
  nsTArray<nsCString> buttons;
  int32_t defaultButton = 0;
  int32_t cancelButton = -1;
};

struct MorphOSMUIModalResult
{
  int32_t buttonIndex = -1;
  bool checked = false;
  nsCString input1;
  nsCString input2;
  int32_t selectedIndex = -1;
  int32_t rgb = -1;
};

class MorphOSMUI
{
public:
  static constexpr uint32_t kDynamicMenuIdBase = 0x46000000UL;
  static constexpr uint32_t kDynamicMenuIdMax  = 0x46FFFFFFUL;

  // Initialize muimaster.library, BlueFoxArea custom class, and Application.mui.
  // Returns false when MOZ_MORPHOS_NO_MUI=1 or MUI initialization fails.
  static bool Init(const MorphOSMUIEventCallbacks& aCallbacks);

  // Dispose Application.mui (after all windows are detached/disposed), custom
  // class, DiskObject, and close muimaster.library. Safe from atexit().
  static void Shutdown();

  static bool IsActive();
  static void* GetApplication();
  static bool IsIconified();
  static void SetIconified(bool aIconified);

  // Register handler for dynamic screenbar menu item return IDs
  // [kDynamicMenuIdBase..kDynamicMenuIdMax]. Invoked outside MUI's dispatch stack.
  static void SetMenuActionHandler(void (*aHandler)(uint32_t aReturnID));

  // Mutate a window's persistent MUIA_Window_Menustrip in-place via
  // MUIM_Menustrip_InitChange / MUIM_Menustrip_ExitChange:
  //   BlueFox | aMiddleMenus... | Settings (Preferences... + MUI...) | aHelpMenu?
  static bool SetWindowMenus(void* aMuiWindow,
                             const nsTArray<MorphOSMUITopMenu>& aMiddleMenus,
                             const MorphOSMUITopMenu* aHelpMenu,
                             uint32_t aAboutReturnID,
                             uint32_t aPreferencesReturnID);
  static void ResetWindowMenus(void* aMuiWindow);

  // Pump MUIM_Application_NewInput until it returns 0, then dispatch queued
  // window notifications outside MUI's OM_SET stack.
  static bool Pump(uint32_t* aIOSignals);
  static bool AreSignalsStale();

  // Drain ARexx commands queued by MUIA_Application_RexxHook.
  static void TakePendingRexxCommands(nsTArray<MorphOSMUIRexxCommand>& aOut);

  static bool CreateWindow(const MorphOSMUIWindowConfig& aConfig,
                           void** aOutMuiWindow,
                           void** aOutMuiArea);
  static void DestroyWindow(void* aMuiWindow, void* aMuiArea);

  static void SetWindowOpen(void* aMuiWindow, bool aOpen);
  static bool IsWindowOpen(void* aMuiWindow);
  static void SetWindowTitle(void* aMuiWindow, const char* aTitle);
  static void SetWindowSleep(void* aMuiWindow, bool aSleep);
  static void SetAreaConstraints(void* aMuiArea,
                                 int32_t aMinW, int32_t aMinH,
                                 int32_t aDefW, int32_t aDefH);
  static bool GetAreaRect(void* aMuiArea,
                          int32_t* aLeft, int32_t* aTop,
                          int32_t* aWidth, int32_t* aHeight);
  static void RedrawArea(void* aMuiArea, bool aFullObject = false);
  static struct Window* GetIntuitionWindow(void* aMuiWindow);
  static struct Screen* GetIntuitionScreen(void* aMuiWindow);

  // Returns the active or primary open MUI Window object for parenting
  // requesters and dialogs, or nullptr if none is open.
  static void* GetActiveOrPrimaryWindow();

  static bool NeedsScrollableMessage(const MorphOSMUIModalConfig& aCfg);
  static bool CanRunModalDialog();

  // Runs a native MUI modal dialog (inputs, listview, checkbox, equal-width
  // buttons) sleeping all other open application windows. Returns false if MUI
  // is inactive/iconified/re-entrant or dialog creation fails so callers fall
  // back cleanly.
  static bool RunModalDialog(const MorphOSMUIModalConfig& aCfg,
                             MorphOSMUIModalResult* aOut);

  // Normalize common Unicode punctuation/spaces, convert UTF-16 to MorphOS
  // system charset, and strip ESC / non-whitespace ASCII control chars for
  // UI text (titles, prompts, menus, ASL labels). Not for filesystem paths.
  static void ConvertUTF16ToSystemText(const nsAString& aSrc, nsACString& aOut);

  // Single-pass word wrapper for MorphOS system-charset text: strips ESC and
  // control chars, preserves explicit \n / \n\n breaks, trims trailing spaces,
  // skips spaces right after soft wraps, and hard-breaks long unspaced tokens.
  static void WrapSystemText(const nsACString& aSrc, nsACString& aOut,
                             size_t aWrapCols = 68);
};

} // namespace widget
} // namespace mozilla

#endif /* MorphOSMUI_h__ */
