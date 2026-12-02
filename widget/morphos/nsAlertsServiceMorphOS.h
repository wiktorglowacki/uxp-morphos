/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsAlertsServiceMorphOS_h__
#define nsAlertsServiceMorphOS_h__

#include "nsIAlertsService.h"

class nsAlertsServiceMorphOS final : public nsIAlertsService
{
public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIALERTSSERVICE

  nsAlertsServiceMorphOS() = default;

  static void Shutdown();

private:
  ~nsAlertsServiceMorphOS() = default;
};

#endif /* nsAlertsServiceMorphOS_h__ */
