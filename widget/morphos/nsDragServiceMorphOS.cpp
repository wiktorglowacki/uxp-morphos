/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsDragServiceMorphOS.h"

NS_IMPL_ISUPPORTS_INHERITED0(nsDragServiceMorphOS, nsBaseDragService)

nsDragServiceMorphOS::nsDragServiceMorphOS()
{
}

nsDragServiceMorphOS::~nsDragServiceMorphOS()
{
}

nsresult
nsDragServiceMorphOS::InvokeDragSessionImpl(
  nsIArray* aTransferableArray,
  nsIScriptableRegion* aDragRgn,
  uint32_t aActionType)
{
  // No native drag source on MorphOS: fail the drag instead of pretending a
  // session is running.  nsBaseDragService::GetCurrentSession() then keeps
  // returning null, which is the state the tooltip listener needs.
  MorphOSInputTrace("drag: InvokeDragSessionImpl (unsupported)");
  return NS_ERROR_NOT_IMPLEMENTED;
}
