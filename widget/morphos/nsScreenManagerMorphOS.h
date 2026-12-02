/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsScreenManagerMorphOS_h___
#define nsScreenManagerMorphOS_h___

#include "nsCOMPtr.h"
#include "nsIScreenManager.h"

struct Screen;

/**
 * MorphOS has exactly one public screen, which is why every lookup below
 * returns the same cached nsScreenMorphOS.  (The base class is nsIScreenManager
 * directly: this tree has nsBaseScreen but no nsBaseScreenManager.)
 */
class nsScreenManagerMorphOS final : public nsIScreenManager
{
public:
  nsScreenManagerMorphOS();

  NS_DECL_ISUPPORTS
  NS_DECL_NSISCREENMANAGER

  /**
   * Re-read the cached screen geometry/depth from the public screen (main
   * thread only).  Called from the app shell when screennotify reports a
   * public screen close/open, i.e. after a Screen Prefs mode change.  Does
   * nothing if the manager (or its screen) was never created.
   */
  static nsresult RefreshScreens(struct Screen* aScreen = nullptr);

private:
  virtual ~nsScreenManagerMorphOS();

  nsresult EnsureInit();

  // The one manager instance, for RefreshScreens() from the app shell's
  // native event drain (main thread only; never create the service there).
  static nsScreenManagerMorphOS* sInstance;

  nsCOMPtr<nsIScreen> mScreen;
};

#endif /* nsScreenManagerMorphOS_h___ */
