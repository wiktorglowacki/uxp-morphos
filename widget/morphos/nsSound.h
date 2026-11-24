/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsSound_h__
#define nsSound_h__

#include "nsISound.h"

/**
 * M4 stub: no AHI output yet.  Every call succeeds silently so that the
 * callers which create @mozilla.org/sound;1 (and tolerate a service that
 * makes no noise) keep working.
 */
class nsSound final : public nsISound
{
public:
  nsSound();

  NS_DECL_ISUPPORTS
  NS_DECL_NSISOUND

private:
  virtual ~nsSound();
};

#endif /* nsSound_h__ */
