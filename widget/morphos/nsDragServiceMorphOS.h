/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsDragServiceMorphOS_h__
#define nsDragServiceMorphOS_h__

#include "nsBaseDragService.h"
#include "nsString.h"
#include "nsTArray.h"

/**
 * External file drop target for Ambient AppWindow/AppIcon drops.  Outgoing
 * drags remain unimplemented so GetCurrentSession() stays null unless an
 * external drop is being dispatched (required by nsXULTooltipListener).
 */
class nsDragServiceMorphOS final : public nsBaseDragService
{
public:
  nsDragServiceMorphOS();

  NS_DECL_ISUPPORTS_INHERITED

  static nsDragServiceMorphOS* GetInstance() { return sInstance; }

  bool BeginExternalFileDrop(const nsTArray<nsCString>& aNativePaths);

  // nsIDragSession overrides for external drops:
  NS_IMETHOD GetData(nsITransferable* aTransferable,
                     uint32_t aItemIndex) override;
  NS_IMETHOD GetNumDropItems(uint32_t* aNumItems) override;
  NS_IMETHOD IsDataFlavorSupported(const char* aDataFlavor,
                                   bool* aRetval) override;

  // nsIDragService override:
  NS_IMETHOD EndDragSession(bool aDoneDrag) override;

protected:
  virtual ~nsDragServiceMorphOS();

  nsresult InvokeDragSessionImpl(nsIArray* aTransferableArray,
                                 nsIScriptableRegion* aDragRgn,
                                 uint32_t aActionType) override;

private:
  static nsDragServiceMorphOS* sInstance;
  nsTArray<nsCOMPtr<nsITransferable>> mExternalDropItems;
};

#endif /* nsDragServiceMorphOS_h__ */
