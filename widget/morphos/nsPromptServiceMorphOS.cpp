/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsPromptServiceMorphOS.h"

#include "MorphOSMUI.h"
#include "nsAutoWindowStateHelper.h"
#include "nsCOMPtr.h"
#include "nsIBaseWindow.h"
#include "nsIDocShellTreeItem.h"
#include "nsIDocShellTreeOwner.h"
#include "nsIInterfaceRequestorUtils.h"
#include "nsIWebNavigation.h"
#include "nsIWidget.h"
#include "nsMemory.h"
#include "nsNativeCharsetUtils.h"
#include "nsReadableUtils.h"
#include "nsString.h"
#include "nsWindow.h"

#include <stdint.h>

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE, and -D_NO_PPCINLINE
// leaves clib prototypes in place while ppcinline/muimaster.h dispatches via muiBase.
#include <exec/types.h>
#include <proto/exec.h>
#define MUIMASTER_BASE_NAME muiBase
#include <ppcinline/muimaster.h>

NS_IMPL_ISUPPORTS(nsPromptServiceMorphOS, nsIPromptService)

namespace {

// Leave room for a full DNS name, scheme, port and localized prompt heading.
const uint32_t kMaxTitleBytes = 512;
const uint32_t kMaxBodyChars = 4096;

class AutoMuiMasterLibrary
{
public:
  AutoMuiMasterLibrary()
    : mBase(OpenLibrary(reinterpret_cast<CONST_STRPTR>("muimaster.library"), 19))
  {}
  ~AutoMuiMasterLibrary() { if (mBase) CloseLibrary(mBase); }
  struct Library* get() const { return mBase; }

private:
  struct Library* mBase;
};

static bool
IsAsciiAlnum(unsigned char aCh)
{
  return (aCh >= '0' && aCh <= '9') ||
         (aCh >= 'A' && aCh <= 'Z') ||
         (aCh >= 'a' && aCh <= 'z');
}

static void
SanitizeTitle(const char16_t* aTitle, const char* aFallback, nsCString& aOut)
{
  aOut.Truncate();
  if (aTitle && aTitle[0]) {
    nsAutoCString sys;
    mozilla::widget::MorphOSMUI::ConvertUTF16ToSystemText(
      nsDependentString(aTitle), sys);
    const char* p = sys.BeginReading();
    const char* end = sys.EndReading();
    for (; p < end && aOut.Length() < kMaxTitleBytes; ++p) {
      unsigned char ch = static_cast<unsigned char>(*p);
      if (ch == '\r' || ch == '\n') {
        aOut.Append(' ');
      } else {
        aOut.Append(*p);
      }
    }
    aOut.Trim(" \t");
  }
  if (aOut.IsEmpty()) {
    aOut.Assign(aFallback);
  }
}

static void
SanitizeBody(const char16_t* aText, nsACString& aOut)
{
  aOut.Truncate();
  if (!aText || !aText[0]) {
    return;
  }

  nsDependentString src(aText);
  if (src.Length() > kMaxBodyChars) {
    nsAutoString truncated(Substring(src, 0, kMaxBodyChars));
    truncated.AppendLiteral("...");
    mozilla::widget::MorphOSMUI::ConvertUTF16ToSystemText(truncated, aOut);
  } else {
    mozilla::widget::MorphOSMUI::ConvertUTF16ToSystemText(src, aOut);
  }
}

static void
FormatButtonLabel(const char16_t* aLabel, const char* aFallback,
                  nsACString& aOut)
{
  aOut.Truncate();
  nsAutoCString cleaned;
  if (aLabel && aLabel[0]) {
    nsAutoCString sys;
    mozilla::widget::MorphOSMUI::ConvertUTF16ToSystemText(
      nsDependentString(aLabel), sys);

    bool usedShortcut = false;
    const char* p = sys.BeginReading();
    const char* end = sys.EndReading();
    for (; p < end; ++p) {
      unsigned char ch = static_cast<unsigned char>(*p);
      if (ch == '\r' || ch == '\n') {
        continue;
      }
      if (ch == '&') {
        if (p + 1 < end && p[1] == '&') {
          cleaned.Append('&');
          ++p;
        } else if (!usedShortcut && p + 1 < end &&
                   IsAsciiAlnum(static_cast<unsigned char>(p[1]))) {
          cleaned.Append('_');
          cleaned.Append(p[1]);
          usedShortcut = true;
          ++p;
        }
        continue;
      }
      // Prevent label characters from splitting MUI gadgets or faking shortcuts.
      if (ch == '|') {
        cleaned.Append('/');
      } else if (ch == '_') {
        cleaned.Append(' ');
      } else if (ch == '*' && cleaned.IsEmpty()) {
        continue;
      } else {
        cleaned.Append(*p);
      }
    }
    cleaned.Trim(" \t");
    while (!cleaned.IsEmpty() && cleaned.First() == '*') {
      cleaned.Cut(0, 1);
      cleaned.Trim(" \t");
    }
  }

  if (cleaned.IsEmpty()) {
    cleaned.Assign(aFallback);
  }
  aOut.Append(cleaned);
}

static void*
ResolveParentMuiWindow(mozIDOMWindowProxy* aParent)
{
  if (aParent) {
    nsCOMPtr<nsIWebNavigation> webNav(do_GetInterface(aParent));
    nsCOMPtr<nsIDocShellTreeItem> treeItem(do_QueryInterface(webNav));
    if (treeItem) {
      nsCOMPtr<nsIDocShellTreeItem> rootItem;
      treeItem->GetRootTreeItem(getter_AddRefs(rootItem));
      nsCOMPtr<nsIDocShellTreeOwner> treeOwner;
      if (rootItem) {
        rootItem->GetTreeOwner(getter_AddRefs(treeOwner));
      }
      nsCOMPtr<nsIBaseWindow> baseWin(do_QueryInterface(treeOwner));
      nsCOMPtr<nsIWidget> widget;
      if (baseWin) {
        baseWin->GetMainWidget(getter_AddRefs(widget));
      }
      if (widget) {
        if (struct Window* nativeWin =
              static_cast<struct Window*>(widget->GetNativeData(NS_NATIVE_WINDOW))) {
          if (nsWindow* win = nsWindow::FindWindow(nativeWin)) {
            if (void* muiWin = win->GetMUIWindow()) {
              if (mozilla::widget::MorphOSMUI::IsWindowOpen(muiWin) &&
                  mozilla::widget::MorphOSMUI::GetIntuitionWindow(muiWin)) {
                return muiWin;
              }
            }
          }
        }
      }
    }
  }
  return mozilla::widget::MorphOSMUI::GetActiveOrPrimaryWindow();
}

static const char*
StandardButtonFallback(uint32_t aTitleFlag)
{
  switch (aTitleFlag) {
    case nsIPromptService::BUTTON_TITLE_OK:        return "OK";
    case nsIPromptService::BUTTON_TITLE_CANCEL:    return "Cancel";
    case nsIPromptService::BUTTON_TITLE_YES:       return "Yes";
    case nsIPromptService::BUTTON_TITLE_NO:        return "No";
    case nsIPromptService::BUTTON_TITLE_SAVE:      return "Save";
    case nsIPromptService::BUTTON_TITLE_DONT_SAVE: return "Don't Save";
    case nsIPromptService::BUTTON_TITLE_REVERT:    return "Revert";
    default:                                       return nullptr;
  }
}

static void
FormatCheckLabel(const char16_t* aLabel, nsCString& aOut)
{
  aOut.Truncate();
  if (!aLabel || !aLabel[0]) {
    return;
  }
  nsAutoCString sys;
  mozilla::widget::MorphOSMUI::ConvertUTF16ToSystemText(
    nsDependentString(aLabel), sys);
  const char* p = sys.BeginReading();
  const char* end = sys.EndReading();
  for (; p < end; ++p) {
    unsigned char ch = static_cast<unsigned char>(*p);
    if (ch == '\r' || ch == '\n') {
      continue;
    }
    if (ch == '&') {
      if (p + 1 < end && p[1] == '&') {
        aOut.Append('&');
        ++p;
      }
      continue;
    }
    aOut.Append(*p);
  }
  aOut.Trim(" \t");
}

// Use Gecko's editor when the native field cannot preserve the initial value.
static bool
FormatSingleLineSystem(const char16_t* aSrc, nsCString& aOut)
{
  aOut.Truncate();
  if (!aSrc || !aSrc[0]) {
    return true;
  }
  const NS_ConvertUTF16toUTF8 original(aSrc);
  nsAutoCString roundTrip;
  return NS_MorphOSUTF8ToSystem(original, aOut) &&
         aOut.FindChar('\033') == kNotFound &&
         aOut.FindChar('\r') == kNotFound &&
         aOut.FindChar('\n') == kNotFound &&
         aOut.FindChar('\0') == kNotFound &&
         NS_MorphOSSystemToUTF8(aOut, roundTrip) && roundTrip == original;
}

static void
FormatSelectItem(const char16_t* aSrc, nsCString& aOut)
{
  aOut.Truncate();
  if (!aSrc || !aSrc[0]) {
    return;
  }
  nsAutoCString sys;
  mozilla::widget::MorphOSMUI::ConvertUTF16ToSystemText(
    nsDependentString(aSrc), sys);
  const char* p = sys.BeginReading();
  const char* end = sys.EndReading();
  for (; p < end; ++p) {
    unsigned char ch = static_cast<unsigned char>(*p);
    if (ch == '\r' || ch == '\n') {
      aOut.Append(' ');
    } else {
      aOut.Append(*p);
    }
  }
}

static nsresult
AssignOutUnicodeFromSystem(const nsCString& aSys, char16_t** aOut)
{
  NS_ENSURE_ARG_POINTER(aOut);
  nsAutoCString utf8;
  if (!NS_MorphOSSystemToUTF8(aSys, utf8)) {
    return NS_ERROR_NOT_IMPLEMENTED;
  }
  const NS_ConvertUTF8toUTF16 wide(utf8);
  char16_t* copy = ToNewUnicode(wide);
  if (!copy) {
    return NS_ERROR_OUT_OF_MEMORY;
  }
  if (*aOut) {
    NS_Free(*aOut);
  }
  *aOut = copy;
  return NS_OK;
}

static void
PrepareModalConfig(mozIDOMWindowProxy* aParent,
                   const char16_t* aTitle, const char* aTitleFallback,
                   const char16_t* aText,
                   const char16_t* aCheckMsg, const bool* aCheckState,
                   mozilla::widget::MorphOSMUIModalConfig& aCfg)
{
  aCfg.refWindow = ResolveParentMuiWindow(aParent);
  SanitizeTitle(aTitle, aTitleFallback, aCfg.title);
  SanitizeBody(aText, aCfg.body);
  if (aCheckMsg && aCheckMsg[0]) {
    FormatCheckLabel(aCheckMsg, aCfg.checkLabel);
    if (!aCfg.checkLabel.IsEmpty()) {
      aCfg.hasCheck = true;
      aCfg.checkInitial = (aCheckState && *aCheckState);
    }
  }
}

static nsresult
RunDialogPrompt(mozIDOMWindowProxy* aParent,
                const mozilla::widget::MorphOSMUIModalConfig& aCfg,
                mozilla::widget::MorphOSMUIModalResult* aOut)
{
  using mozilla::widget::MorphOSMUI;
  if (!MorphOSMUI::CanRunModalDialog() || aCfg.buttons.IsEmpty()) {
    return NS_ERROR_NOT_IMPLEMENTED;
  }

  nsAutoWindowStateHelper windowStateHelper(
    aParent ? nsPIDOMWindowOuter::From(aParent) : nullptr);
  if (!windowStateHelper.DefaultEnabled()) {
    *aOut = mozilla::widget::MorphOSMUIModalResult();
    aOut->buttonIndex = aCfg.cancelButton;
    return NS_OK;
  }

  return MorphOSMUI::RunModalDialog(aCfg, aOut)
         ? NS_OK : NS_ERROR_NOT_IMPLEMENTED;
}

static nsresult
RunButtonPrompt(mozIDOMWindowProxy* aParent,
                const mozilla::widget::MorphOSMUIModalConfig& aCfg,
                mozilla::widget::MorphOSMUIModalResult* aOut)
{
  using mozilla::widget::MorphOSMUI;
  const size_t count = aCfg.buttons.Length();
  const bool appAvailable = MorphOSMUI::IsActive() && !MorphOSMUI::IsIconified();
  if (aCfg.hasCheck || aCfg.cancelButton != static_cast<int32_t>(count) - 1 ||
      (appAvailable && MorphOSMUI::NeedsScrollableMessage(aCfg))) {
    return RunDialogPrompt(aParent, aCfg, aOut);
  }

  AutoMuiMasterLibrary muiLib;
  struct Library* muiBase = muiLib.get();
  if (!muiBase) {
    return NS_ERROR_NOT_AVAILABLE;
  }

  nsAutoWindowStateHelper windowStateHelper(
    aParent ? nsPIDOMWindowOuter::From(aParent) : nullptr);
  if (!windowStateHelper.DefaultEnabled()) {
    *aOut = mozilla::widget::MorphOSMUIModalResult();
    aOut->buttonIndex = aCfg.cancelButton;
    return NS_OK;
  }

  nsAutoCString gadgets;
  for (size_t i = 0; i < count; ++i) {
    if (i) {
      gadgets.Append('|');
    }
    if (static_cast<int32_t>(i) == aCfg.defaultButton) {
      gadgets.Append('*');
    }
    gadgets.Append(aCfg.buttons[i]);
  }

  APTR app = appAvailable ? MorphOSMUI::GetApplication() : nullptr;
  nsAutoCString wrappedBody;
  MorphOSMUI::WrapSystemText(aCfg.body, wrappedBody, 68);
  ULONG params[] = { reinterpret_cast<ULONG>(wrappedBody.get()) };
  char format[] = "%s";
  const LONG result = MUI_RequestA(app, app ? aCfg.refWindow : nullptr, 0,
                                  const_cast<char*>(aCfg.title.get()),
                                  gadgets.BeginWriting(), format, params);
  // MUI numbers the last button zero and the preceding buttons from one.
  aOut->buttonIndex = result > 0 && static_cast<size_t>(result) < count
                      ? result - 1 : aCfg.cancelButton;
  return NS_OK;
}

} // namespace

NS_IMETHODIMP
nsPromptServiceMorphOS::Alert(mozIDOMWindowProxy* aParent,
                              const char16_t* aDialogTitle,
                              const char16_t* aText)
{
  mozilla::widget::MorphOSMUIModalConfig cfg;
  PrepareModalConfig(aParent, aDialogTitle, "Alert", aText, nullptr, nullptr, cfg);
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_OK"));
  cfg.cancelButton = 0;
  mozilla::widget::MorphOSMUIModalResult result;
  return RunButtonPrompt(aParent, cfg, &result);
}

NS_IMETHODIMP
nsPromptServiceMorphOS::AlertCheck(mozIDOMWindowProxy* aParent,
                                   const char16_t* aDialogTitle,
                                   const char16_t* aText,
                                   const char16_t* aCheckMsg,
                                   bool* aCheckState)
{
  if (!aCheckMsg || !aCheckMsg[0]) {
    return Alert(aParent, aDialogTitle, aText);
  }

  mozilla::widget::MorphOSMUIModalConfig cfg;
  PrepareModalConfig(aParent, aDialogTitle, "Alert", aText,
                     aCheckMsg, aCheckState, cfg);
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_OK"));
  cfg.defaultButton = 0;
  cfg.cancelButton = 0;

  mozilla::widget::MorphOSMUIModalResult res;
  nsresult rv = RunDialogPrompt(aParent, cfg, &res);
  NS_ENSURE_SUCCESS(rv, rv);
  if (aCheckState) {
    *aCheckState = res.checked;
  }
  return NS_OK;
}

NS_IMETHODIMP
nsPromptServiceMorphOS::Confirm(mozIDOMWindowProxy* aParent,
                                const char16_t* aDialogTitle,
                                const char16_t* aText,
                                bool* _retval)
{
  NS_ENSURE_ARG_POINTER(_retval);
  mozilla::widget::MorphOSMUIModalConfig cfg;
  PrepareModalConfig(aParent, aDialogTitle, "Confirm", aText, nullptr, nullptr, cfg);
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_OK"));
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_Cancel"));
  cfg.cancelButton = 1;
  mozilla::widget::MorphOSMUIModalResult result;
  const nsresult rv = RunButtonPrompt(aParent, cfg, &result);
  NS_ENSURE_SUCCESS(rv, rv);
  *_retval = result.buttonIndex == 0;
  return NS_OK;
}

NS_IMETHODIMP
nsPromptServiceMorphOS::ConfirmCheck(mozIDOMWindowProxy* aParent,
                                     const char16_t* aDialogTitle,
                                     const char16_t* aText,
                                     const char16_t* aCheckMsg,
                                     bool* aCheckState,
                                     bool* _retval)
{
  NS_ENSURE_ARG_POINTER(_retval);
  if (!aCheckMsg || !aCheckMsg[0]) {
    return Confirm(aParent, aDialogTitle, aText, _retval);
  }

  mozilla::widget::MorphOSMUIModalConfig cfg;
  PrepareModalConfig(aParent, aDialogTitle, "Confirm", aText,
                     aCheckMsg, aCheckState, cfg);
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_OK"));
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_Cancel"));
  cfg.defaultButton = 0;
  cfg.cancelButton = 1;

  mozilla::widget::MorphOSMUIModalResult res;
  nsresult rv = RunDialogPrompt(aParent, cfg, &res);
  NS_ENSURE_SUCCESS(rv, rv);
  if (aCheckState) {
    *aCheckState = res.checked;
  }
  *_retval = (res.buttonIndex == 0);
  return NS_OK;
}

NS_IMETHODIMP
nsPromptServiceMorphOS::ConfirmEx(mozIDOMWindowProxy* aParent,
                                  const char16_t* aDialogTitle,
                                  const char16_t* aText,
                                  uint32_t aButtonFlags,
                                  const char16_t* aButton0Title,
                                  const char16_t* aButton1Title,
                                  const char16_t* aButton2Title,
                                  const char16_t* aCheckMsg,
                                  bool* aCheckState,
                                  int32_t* _retval)
{
  NS_ENSURE_ARG_POINTER(_retval);
  if (aButtonFlags & nsIPromptService::BUTTON_DELAY_ENABLE) {
    return NS_ERROR_NOT_IMPLEMENTED;
  }

  const char16_t* customTitles[3] = { aButton0Title, aButton1Title, aButton2Title };
  bool hasButton[3] = { false, false, false };
  nsAutoString labels[3];
  const char* fallbacks[3] = { "OK", "Cancel", "No" };

  for (int i = 0; i < 3; ++i) {
    uint32_t titleFlag = (aButtonFlags >> (i * 8)) & 0xff;
    if (titleFlag == 0) {
      continue;
    }
    if (titleFlag == nsIPromptService::BUTTON_TITLE_IS_STRING) {
      if (customTitles[i] && customTitles[i][0]) {
        labels[i].Assign(customTitles[i]);
        hasButton[i] = true;
      }
    } else if (const char* stdLabel = StandardButtonFallback(titleFlag)) {
      CopyASCIItoUTF16(stdLabel, labels[i]);
      fallbacks[i] = stdLabel;
      hasButton[i] = true;
    }
  }

  // Place button1 (Cancel) rightmost so MUI's 0 return (rightmost/Esc/close)
  // matches Gecko's Cancel convention while keeping Positive on the left.
  int32_t order[3];
  int32_t count = 0;
  if (hasButton[0]) {
    order[count++] = 0;
  }
  if (hasButton[2]) {
    order[count++] = 2;
  }
  if (hasButton[1]) {
    order[count++] = 1;
  }

  if (count == 0) {
    return NS_ERROR_INVALID_ARG;
  }

  const int32_t defaultBtn = static_cast<int32_t>((aButtonFlags >> 24) & 0x3);
  mozilla::widget::MorphOSMUIModalConfig cfg;
  PrepareModalConfig(aParent, aDialogTitle, "Confirm", aText, aCheckMsg,
                     aCheckState, cfg);
  cfg.cancelButton = hasButton[1] ? count - 1 : -1;
  for (int32_t k = 0; k < count; ++k) {
    const int32_t idx = order[k];
    nsAutoCString formatted;
    FormatButtonLabel(labels[idx].get(), fallbacks[idx], formatted);
    cfg.buttons.AppendElement(formatted);
    if (idx == defaultBtn) {
      cfg.defaultButton = k;
    }
  }

  mozilla::widget::MorphOSMUIModalResult result;
  const nsresult rv = RunButtonPrompt(aParent, cfg, &result);
  NS_ENSURE_SUCCESS(rv, rv);
  if (aCheckState && cfg.hasCheck) {
    *aCheckState = result.checked;
  }
  *_retval = result.buttonIndex >= 0 ? order[result.buttonIndex] : 1;
  return NS_OK;
}

NS_IMETHODIMP
nsPromptServiceMorphOS::Prompt(mozIDOMWindowProxy* aParent,
                               const char16_t* aDialogTitle,
                               const char16_t* aText,
                               char16_t** aValue,
                               const char16_t* aCheckMsg,
                               bool* aCheckState,
                               bool* _retval)
{
  NS_ENSURE_ARG_POINTER(_retval);
  NS_ENSURE_ARG_POINTER(aValue);

  mozilla::widget::MorphOSMUIModalConfig cfg;
  PrepareModalConfig(aParent, aDialogTitle, "Prompt", aText,
                     aCheckMsg, aCheckState, cfg);
  cfg.hasInput1 = true;
  if (!FormatSingleLineSystem(*aValue, cfg.inputValue1)) {
    return NS_ERROR_NOT_IMPLEMENTED;
  }
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_OK"));
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_Cancel"));
  cfg.defaultButton = 0;
  cfg.cancelButton = 1;

  mozilla::widget::MorphOSMUIModalResult res;
  nsresult rv = RunDialogPrompt(aParent, cfg, &res);
  NS_ENSURE_SUCCESS(rv, rv);

  const bool ok = (res.buttonIndex == 0);
  *_retval = ok;
  if (ok) {
    rv = AssignOutUnicodeFromSystem(res.input1, aValue);
    if (NS_FAILED(rv)) {
      return rv;
    }
    if (aCheckState && cfg.hasCheck) {
      *aCheckState = res.checked;
    }
  }
  return NS_OK;
}

NS_IMETHODIMP
nsPromptServiceMorphOS::PromptUsernameAndPassword(mozIDOMWindowProxy* aParent,
                                                  const char16_t* aDialogTitle,
                                                  const char16_t* aText,
                                                  char16_t** aUsername,
                                                  char16_t** aPassword,
                                                  const char16_t* aCheckMsg,
                                                  bool* aCheckState,
                                                  bool* _retval)
{
  NS_ENSURE_ARG_POINTER(_retval);
  NS_ENSURE_ARG_POINTER(aUsername);
  NS_ENSURE_ARG_POINTER(aPassword);

  mozilla::widget::MorphOSMUIModalConfig cfg;
  PrepareModalConfig(aParent, aDialogTitle, "Authentication Required", aText,
                     aCheckMsg, aCheckState, cfg);
  cfg.hasInput1 = true;
  cfg.inputLabel1.AssignLiteral("User Name:");
  if (!FormatSingleLineSystem(*aUsername, cfg.inputValue1) ||
      !FormatSingleLineSystem(*aPassword, cfg.inputValue2)) {
    return NS_ERROR_NOT_IMPLEMENTED;
  }
  cfg.inputSecret1 = false;

  cfg.hasInput2 = true;
  cfg.inputLabel2.AssignLiteral("Password:");
  cfg.inputSecret2 = true;

  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_OK"));
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_Cancel"));
  cfg.defaultButton = 0;
  cfg.cancelButton = 1;

  mozilla::widget::MorphOSMUIModalResult res;
  nsresult rv = RunDialogPrompt(aParent, cfg, &res);
  NS_ENSURE_SUCCESS(rv, rv);

  const bool ok = (res.buttonIndex == 0);
  *_retval = ok;
  if (ok) {
    rv = AssignOutUnicodeFromSystem(res.input1, aUsername);
    if (NS_FAILED(rv)) {
      return rv;
    }
    rv = AssignOutUnicodeFromSystem(res.input2, aPassword);
    if (NS_FAILED(rv)) {
      return rv;
    }
    if (aCheckState && cfg.hasCheck) {
      *aCheckState = res.checked;
    }
  }
  return NS_OK;
}

NS_IMETHODIMP
nsPromptServiceMorphOS::PromptPassword(mozIDOMWindowProxy* aParent,
                                       const char16_t* aDialogTitle,
                                       const char16_t* aText,
                                       char16_t** aPassword,
                                       const char16_t* aCheckMsg,
                                       bool* aCheckState,
                                       bool* _retval)
{
  NS_ENSURE_ARG_POINTER(_retval);
  NS_ENSURE_ARG_POINTER(aPassword);

  mozilla::widget::MorphOSMUIModalConfig cfg;
  PrepareModalConfig(aParent, aDialogTitle, "Password Required", aText,
                     aCheckMsg, aCheckState, cfg);
  cfg.hasInput1 = true;
  cfg.inputLabel1.AssignLiteral("Password:");
  if (!FormatSingleLineSystem(*aPassword, cfg.inputValue1)) {
    return NS_ERROR_NOT_IMPLEMENTED;
  }
  cfg.inputSecret1 = true;

  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_OK"));
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_Cancel"));
  cfg.defaultButton = 0;
  cfg.cancelButton = 1;

  mozilla::widget::MorphOSMUIModalResult res;
  nsresult rv = RunDialogPrompt(aParent, cfg, &res);
  NS_ENSURE_SUCCESS(rv, rv);

  const bool ok = (res.buttonIndex == 0);
  *_retval = ok;
  if (ok) {
    rv = AssignOutUnicodeFromSystem(res.input1, aPassword);
    if (NS_FAILED(rv)) {
      return rv;
    }
    if (aCheckState && cfg.hasCheck) {
      *aCheckState = res.checked;
    }
  }
  return NS_OK;
}

NS_IMETHODIMP
nsPromptServiceMorphOS::Select(mozIDOMWindowProxy* aParent,
                               const char16_t* aDialogTitle,
                               const char16_t* aText,
                               uint32_t aCount,
                               const char16_t** aSelectList,
                               int32_t* aOutSelection,
                               bool* _retval)
{
  NS_ENSURE_ARG_POINTER(_retval);
  NS_ENSURE_ARG_POINTER(aOutSelection);
  if (aCount > 0 && !aSelectList) {
    return NS_ERROR_INVALID_ARG;
  }

  mozilla::widget::MorphOSMUIModalConfig cfg;
  PrepareModalConfig(aParent, aDialogTitle, "Select", aText,
                     nullptr, nullptr, cfg);
  cfg.hasSelect = true;
  cfg.selectItems.SetCapacity(aCount);
  for (uint32_t i = 0; i < aCount; ++i) {
    nsAutoCString entry;
    FormatSelectItem(aSelectList[i], entry);
    cfg.selectItems.AppendElement(entry);
  }
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_OK"));
  cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_Cancel"));
  cfg.defaultButton = 0;
  cfg.cancelButton = 1;

  mozilla::widget::MorphOSMUIModalResult res;
  nsresult rv = RunDialogPrompt(aParent, cfg, &res);
  NS_ENSURE_SUCCESS(rv, rv);

  const bool ok =
    (res.buttonIndex == 0 && res.selectedIndex >= 0 &&
     static_cast<uint32_t>(res.selectedIndex) < aCount);
  *_retval = ok;
  if (ok) {
    *aOutSelection = res.selectedIndex;
  }
  return NS_OK;
}
