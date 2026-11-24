/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsIdleServiceMorphOS.h"

NS_IMPL_ISUPPORTS_INHERITED0(nsIdleServiceMorphOS, nsIdleService)

bool
nsIdleServiceMorphOS::PollIdleTime(uint32_t* aIdleTime)
{
  return false;
}
