/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsClipboard_h__
#define nsClipboard_h__

#include "nsCOMPtr.h"
#include "nsBaseClipboard.h"
#include "nsITransferable.h"

// Public text/HTML are copied through clipboard.library V52. Read native data
// on demand: the library has no change notifications or ownership token, so a
// retained transferable cannot safely supply private flavors after another app
// replaces the clip. Images, private flavors and selection/find are unsupported.
class nsClipboard : public nsBaseClipboard
{
public:
  nsClipboard();

  NS_DECL_ISUPPORTS_INHERITED

  NS_IMETHOD SetData(nsITransferable* aTransferable, nsIClipboardOwner* aOwner,
                     int32_t aWhichClipboard) override;

protected:
  virtual ~nsClipboard();

  NS_IMETHOD SetNativeClipboardData(int32_t aWhichClipboard) override;
  NS_IMETHOD GetNativeClipboardData(nsITransferable* aTransferable,
                                    int32_t aWhichClipboard) override;
  NS_IMETHOD HasDataMatchingFlavors(const char** aFlavorList, uint32_t aLength,
                                    int32_t aWhichClipboard,
                                    bool* _retval) override;
  NS_IMETHOD SupportsSelectionClipboard(bool* _retval) override;
  NS_IMETHOD SupportsFindClipboard(bool* _retval) override;
};

#endif /* nsClipboard_h__ */
