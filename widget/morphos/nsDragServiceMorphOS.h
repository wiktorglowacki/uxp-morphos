/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsDragServiceMorphOS_h__
#define nsDragServiceMorphOS_h__

#include "nsBaseDragService.h"

/**
 * There is no native drag implementation on MorphOS yet.  The service still
 * has to exist: nsXULTooltipListener::HandleEvent() does
 *
 *   dragService = do_GetService("@mozilla.org/widget/dragservice;1");
 *   NS_ENSURE_TRUE(dragService, NS_OK);
 *
 * before every mousemove/mouseout, so without a registered service no tooltip
 * is ever created (and any other caller that hard-requires the service fails).
 * GetCurrentSession() only reports a session while a drag is in progress, so
 * this stub answers "no drag" and the drag itself fails cleanly.
 */
class nsDragServiceMorphOS final : public nsBaseDragService
{
public:
  nsDragServiceMorphOS();

  NS_DECL_ISUPPORTS_INHERITED

protected:
  virtual ~nsDragServiceMorphOS();

  nsresult InvokeDragSessionImpl(nsIArray* aTransferableArray,
                                 nsIScriptableRegion* aDragRgn,
                                 uint32_t aActionType) override;
};

#endif /* nsDragServiceMorphOS_h__ */
