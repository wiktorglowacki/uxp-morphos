/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsIdleServiceMorphOS_h__
#define nsIdleServiceMorphOS_h__

#include "nsIdleService.h"

/**
 * MorphOS exposes no system idle time, so the service never polls and the
 * base class falls back to user-inactivity notifications only.
 */
class nsIdleServiceMorphOS final : public nsIdleService
{
public:
  NS_DECL_ISUPPORTS_INHERITED

  static already_AddRefed<nsIdleServiceMorphOS> GetInstance()
  {
    RefPtr<nsIdleServiceMorphOS> idleService =
      nsIdleService::GetInstance().downcast<nsIdleServiceMorphOS>();
    if (!idleService) {
      idleService = new nsIdleServiceMorphOS();
    }

    return idleService.forget();
  }

  virtual bool PollIdleTime(uint32_t* aIdleTime) override;

private:
  nsIdleServiceMorphOS() {}
  virtual ~nsIdleServiceMorphOS() {}
};

#endif /* nsIdleServiceMorphOS_h__ */
