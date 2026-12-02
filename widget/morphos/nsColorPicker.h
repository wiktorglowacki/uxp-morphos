/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsColorPicker_h__
#define nsColorPicker_h__

#include "nsCOMPtr.h"
#include "nsIColorPicker.h"
#include "nsPIDOMWindow.h"
#include "nsString.h"

class nsColorPicker final : public nsIColorPicker
{
public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSICOLORPICKER

private:
  ~nsColorPicker() = default;

  nsCOMPtr<nsPIDOMWindowInner> mParent;
  nsCString mTitle;
  int32_t mInitialRGB = 0;
};

#endif
