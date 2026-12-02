/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsColorPicker.h"

#include "MorphOSMUI.h"
#include "WidgetUtils.h"
#include "nsColor.h"
#include "nsPrintfCString.h"
#include "nsThreadUtils.h"
#include "nsWindow.h"

using mozilla::widget::MorphOSMUI;
using mozilla::widget::MorphOSMUIModalConfig;
using mozilla::widget::MorphOSMUIModalResult;
using mozilla::widget::WidgetUtils;

NS_IMPL_ISUPPORTS(nsColorPicker, nsIColorPicker)

NS_IMETHODIMP
nsColorPicker::Init(mozIDOMWindowProxy* aParent, const nsAString& aTitle,
                    const nsAString& aInitialColor)
{
  NS_ENSURE_ARG_POINTER(aParent);
  nscolor color;
  if (aInitialColor.Length() != 7 || aInitialColor[0] != '#' ||
      !NS_HexToRGBA(Substring(aInitialColor, 1), nsHexColorType::NoAlpha, &color)) {
    return NS_ERROR_INVALID_ARG;
  }

  mParent = nsPIDOMWindowOuter::From(aParent)->GetCurrentInnerWindow();
  MorphOSMUI::ConvertUTF16ToSystemText(aTitle, mTitle);
  mTitle.ReplaceChar("\r\n", ' ');
  mInitialRGB = (NS_GET_R(color) << 16) | (NS_GET_G(color) << 8) | NS_GET_B(color);
  return mParent ? NS_OK : NS_ERROR_NOT_AVAILABLE;
}

NS_IMETHODIMP
nsColorPicker::Open(nsIColorPickerShownCallback* aCallback)
{
  NS_ENSURE_ARG_POINTER(aCallback);
  NS_ENSURE_TRUE(mParent, NS_ERROR_NOT_INITIALIZED);

  nsCOMPtr<nsPIDOMWindowInner> parent = mParent;
  nsCOMPtr<nsIColorPickerShownCallback> callback = aCallback;
  nsCString title = mTitle;
  const int32_t initialRGB = mInitialRGB;
  return NS_DispatchToMainThread(NS_NewRunnableFunction([parent, callback, title, initialRGB]() {
    auto* outer = nsPIDOMWindowOuter::GetFromCurrentInner(parent);
    nsCOMPtr<nsIWidget> widget = WidgetUtils::DOMWindowToWidget(outer);
    auto* top = widget ? widget->GetTopLevelWidget() : nullptr;
    auto* native = top ? static_cast<struct Window*>(top->GetNativeData(NS_NATIVE_WINDOW))
                       : nullptr;
    nsWindow* parentWindow = native ? nsWindow::FindWindow(native) : nullptr;
    void* muiWindow = parentWindow ? parentWindow->GetMUIWindow() : nullptr;
    nsAutoString color;

    if (MorphOSMUI::IsActive() && parentWindow && native) {
      MorphOSMUIModalConfig cfg;
      cfg.refWindow = muiWindow;
      cfg.title = title;
      cfg.initialRGB = initialRGB;
      cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_OK"));
      cfg.buttons.AppendElement(NS_LITERAL_CSTRING("_Cancel"));
      cfg.cancelButton = 1;

      MorphOSMUIModalResult result;
      if (MorphOSMUI::RunModalDialog(cfg, &result) && result.rgb >= 0 &&
          result.rgb != initialRGB && nsPIDOMWindowOuter::GetFromCurrentInner(parent)) {
        CopyASCIItoUTF16(nsPrintfCString("#%06x", static_cast<unsigned>(result.rgb)), color);
      }
    }
    // A one-shot result keeps cancel from modifying the HTML input.
    callback->Done(color);
  }));
}
