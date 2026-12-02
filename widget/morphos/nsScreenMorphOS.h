/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsScreenMorphOS_h___
#define nsScreenMorphOS_h___

#include "nsBaseScreen.h"
#include "nsRect.h"

struct Screen;

/**
 * The single MorphOS public screen the browser runs on.  The geometry and
 * depth are copied out of the locked screen at construction time and re-read
 * by RefreshAttributes() after a screen mode change.
 */
class nsScreenMorphOS final : public nsBaseScreen
{
public:
  nsScreenMorphOS();

  NS_IMETHOD GetId(uint32_t* aId) override;
  NS_IMETHOD GetRect(int32_t* aLeft, int32_t* aTop, int32_t* aWidth,
                     int32_t* aHeight) override;
  NS_IMETHOD GetAvailRect(int32_t* aLeft, int32_t* aTop, int32_t* aWidth,
                          int32_t* aHeight) override;
  NS_IMETHOD GetPixelDepth(int32_t* aPixelDepth) override;
  NS_IMETHOD GetColorDepth(int32_t* aColorDepth) override;

  /**
   * Re-read the public screen geometry and depth into the cached values
   * (main thread only).  Called when screennotify reports that the public
   * screen closed or reopened, which is what a Screen Prefs mode change
   * looks like.  If the screen cannot be locked the last known values are
   * kept.
   */
  void RefreshAttributes(struct Screen* aScreen = nullptr);

private:
  virtual ~nsScreenMorphOS();

  nsIntRect mRect;
  nsIntRect mAvailRect;
  uint32_t mId;
  int32_t mPixelDepth;
};

#endif /* nsScreenMorphOS_h___ */
