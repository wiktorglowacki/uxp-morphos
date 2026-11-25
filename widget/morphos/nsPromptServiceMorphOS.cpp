/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsPromptServiceMorphOS.h"

#include "nsNativeCharsetUtils.h"
#include "nsReadableUtils.h"
#include "nsString.h"

#include <stdint.h>

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE, and -D_NO_PPCINLINE
// leaves clib prototypes in place while ppcinline/muimaster.h dispatches via muiBase.
#include <exec/types.h>
#include <proto/exec.h>
#define MUIMASTER_BASE_NAME muiBase
#include <ppcinline/muimaster.h>

NS_IMPL_ISUPPORTS(nsPromptServiceMorphOS, nsIPromptService)

namespace {

const uint32_t kMaxTitleBytes = 256;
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
    NS_MorphOSUTF8ToSystem(NS_ConvertUTF16toUTF8(aTitle), sys);
    const char* p = sys.BeginReading();
    const char* end = sys.EndReading();
    for (; p < end && aOut.Length() < kMaxTitleBytes; ++p) {
      unsigned char ch = static_cast<unsigned char>(*p);
      if (ch == '\033') {
        continue;
      }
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
  nsAutoCString utf8;
  if (src.Length() > kMaxBodyChars) {
    CopyUTF16toUTF8(Substring(src, 0, kMaxBodyChars), utf8);
    utf8.AppendLiteral("...");
  } else {
    CopyUTF16toUTF8(src, utf8);
  }

  nsAutoCString sys;
  NS_MorphOSUTF8ToSystem(utf8, sys);

  const char* p = sys.BeginReading();
  const char* end = sys.EndReading();
  for (; p < end; ++p) {
    unsigned char ch = static_cast<unsigned char>(*p);
    // Strip ESC so untrusted text cannot inject MUI text-engine format codes.
    if (ch == '\033') {
      continue;
    }
    if (ch == '\r') {
      if (p + 1 < end && p[1] == '\n') {
        ++p;
      }
      aOut.Append('\n');
    } else {
      aOut.Append(*p);
    }
  }
}

static void
FormatButtonLabel(const char16_t* aLabel, bool aIsDefault,
                  const char* aFallback, nsACString& aOut)
{
  aOut.Truncate();
  nsAutoCString cleaned;
  if (aLabel && aLabel[0]) {
    nsAutoCString sys;
    NS_MorphOSUTF8ToSystem(NS_ConvertUTF16toUTF8(aLabel), sys);

    bool usedShortcut = false;
    const char* p = sys.BeginReading();
    const char* end = sys.EndReading();
    for (; p < end; ++p) {
      unsigned char ch = static_cast<unsigned char>(*p);
      if (ch == '\033' || ch == '\r' || ch == '\n') {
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
  if (aIsDefault) {
    aOut.Append('*');
  }
  aOut.Append(cleaned);
}

static nsresult
RunMuiRequester(const char16_t* aTitle, const char* aTitleFallback,
                const char16_t* aText, const nsACString& aGadgets,
                LONG* aOutResult)
{
  AutoMuiMasterLibrary muiLib;
  struct Library* muiBase = muiLib.get();
  if (!muiBase) {
    return NS_ERROR_NOT_AVAILABLE;
  }

  nsAutoCString sysTitle;
  SanitizeTitle(aTitle, aTitleFallback, sysTitle);

  nsAutoCString sysBody;
  SanitizeBody(aText, sysBody);

  nsAutoCString gadgets(aGadgets);
  ULONG params[1] = { reinterpret_cast<ULONG>(sysBody.get()) };
  char fmt[] = "%s";
  *aOutResult = MUI_RequestA(nullptr, nullptr, 0,
                             const_cast<char*>(sysTitle.get()),
                             const_cast<char*>(gadgets.get()),
                             fmt,
                             reinterpret_cast<APTR>(params));
  return NS_OK;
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

} // namespace

NS_IMETHODIMP
nsPromptServiceMorphOS::Alert(mozIDOMWindowProxy* aParent,
                              const char16_t* aDialogTitle,
                              const char16_t* aText)
{
  LONG rc = 0;
  return RunMuiRequester(aDialogTitle, "Alert", aText,
                         NS_LITERAL_CSTRING("*_OK"), &rc);
}

NS_IMETHODIMP
nsPromptServiceMorphOS::AlertCheck(mozIDOMWindowProxy* aParent,
                                   const char16_t* aDialogTitle,
                                   const char16_t* aText,
                                   const char16_t* aCheckMsg,
                                   bool* aCheckState)
{
  return NS_ERROR_NOT_IMPLEMENTED;
}

NS_IMETHODIMP
nsPromptServiceMorphOS::Confirm(mozIDOMWindowProxy* aParent,
                                const char16_t* aDialogTitle,
                                const char16_t* aText,
                                bool* _retval)
{
  NS_ENSURE_ARG_POINTER(_retval);
  LONG rc = 0;
  nsresult rv = RunMuiRequester(aDialogTitle, "Confirm", aText,
                                NS_LITERAL_CSTRING("*_OK|_Cancel"), &rc);
  if (NS_FAILED(rv)) {
    return rv;
  }
  *_retval = (rc == 1);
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
  return NS_ERROR_NOT_IMPLEMENTED;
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
  if ((aCheckMsg && aCheckMsg[0]) ||
      (aButtonFlags & nsIPromptService::BUTTON_DELAY_ENABLE)) {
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

  int32_t defaultBtn = static_cast<int32_t>((aButtonFlags >> 24) & 0x3);
  nsAutoCString gadgets;
  for (int32_t k = 0; k < count; ++k) {
    if (k > 0) {
      gadgets.Append('|');
    }
    int32_t idx = order[k];
    nsAutoCString formatted;
    FormatButtonLabel(labels[idx].get(), idx == defaultBtn, fallbacks[idx],
                      formatted);
    gadgets.Append(formatted);
  }

  LONG rc = 0;
  nsresult rv = RunMuiRequester(aDialogTitle, "Confirm", aText, gadgets, &rc);
  if (NS_FAILED(rv)) {
    return rv;
  }

  // MUI numbers gadgets left-to-right as 1, 2, ..., count-1, 0.
  if (rc > 0 && rc < count) {
    *_retval = order[rc - 1];
  } else {
    *_retval = order[count - 1];
  }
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
  return NS_ERROR_NOT_IMPLEMENTED;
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
  return NS_ERROR_NOT_IMPLEMENTED;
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
  return NS_ERROR_NOT_IMPLEMENTED;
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
  return NS_ERROR_NOT_IMPLEMENTED;
}
