/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsPromptServiceMorphOS_h__
#define nsPromptServiceMorphOS_h__

#include "nsIPromptService.h"

class nsPromptServiceMorphOS final : public nsIPromptService
{
public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIPROMPTSERVICE

  nsPromptServiceMorphOS() {}

private:
  ~nsPromptServiceMorphOS() {}
};

#endif // nsPromptServiceMorphOS_h__
