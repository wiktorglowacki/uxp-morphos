/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsScreenMorphOS.h"

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE.
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <intuition/intuition.h>
#include <intuition/extensions.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <utility/tagitem.h>

nsScreenMorphOS::nsScreenMorphOS()
  : mRect(0, 0, 0, 0)
  , mAvailRect(0, 0, 0, 0)
  , mId(0)
  , mPixelDepth(24)
{
  RefreshAttributes();
}

void
nsScreenMorphOS::RefreshAttributes(struct Screen* aScreen)
{
  bool locked = false;
  struct Screen* screen = aScreen;
  if (!screen) {
    screen = LockPubScreen(nullptr);
    locked = (screen != nullptr);
  }
  if (!screen) {
    // Headless (xpcshell), or the public screen is between close and reopen
    // (a mode change in flight): keep the last known values.
    return;
  }

  int32_t width = screen->Width;
  int32_t height = screen->Height;

  // SI_ScreenTitlebarHeight is the authoritative skin-dependent value; a
  // hidden or disappearing bar reports 0, so BarHeight + 1 (the compat form)
  // is the fallback.  Keep this in sync with nsWindow::MakeFullScreen.
  int32_t titlebar = 0;
  struct DrawInfo* drawInfo = GetScreenDrawInfo(screen);
  if (drawInfo) {
    titlebar = static_cast<int32_t>(
      GetSkinInfoAttr(drawInfo, SI_ScreenTitlebarHeight, TAG_DONE));
    FreeScreenDrawInfo(screen, drawInfo);
  }
  if (titlebar <= 0) {
    titlebar = screen->BarHeight + 1;
  }

  mRect.SetRect(0, 0, width, height);
  mAvailRect.SetRect(0, titlebar, width,
                     height > titlebar ? height - titlebar : 0);
  mPixelDepth = GetBitMapAttr(screen->RastPort.BitMap, BMA_DEPTH);
  mId = 1;

  if (locked) {
    UnlockPubScreen(nullptr, screen);
  }
}

nsScreenMorphOS::~nsScreenMorphOS()
{
}

NS_IMETHODIMP
nsScreenMorphOS::GetId(uint32_t* aId)
{
  *aId = mId;
  return NS_OK;
}

NS_IMETHODIMP
nsScreenMorphOS::GetRect(int32_t* aLeft, int32_t* aTop, int32_t* aWidth,
                         int32_t* aHeight)
{
  *aLeft = mRect.x;
  *aTop = mRect.y;
  *aWidth = mRect.width;
  *aHeight = mRect.height;
  return NS_OK;
}

NS_IMETHODIMP
nsScreenMorphOS::GetAvailRect(int32_t* aLeft, int32_t* aTop, int32_t* aWidth,
                              int32_t* aHeight)
{
  *aLeft = mAvailRect.x;
  *aTop = mAvailRect.y;
  *aWidth = mAvailRect.width;
  *aHeight = mAvailRect.height;
  return NS_OK;
}

NS_IMETHODIMP
nsScreenMorphOS::GetPixelDepth(int32_t* aPixelDepth)
{
  *aPixelDepth = mPixelDepth;
  return NS_OK;
}

NS_IMETHODIMP
nsScreenMorphOS::GetColorDepth(int32_t* aColorDepth)
{
  *aColorDepth = mPixelDepth;
  return NS_OK;
}
