/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "WakeLockListenerMorphOS.h"

#include "mozilla/RefPtr.h"
#include "mozilla/StaticPtr.h"
#include "nsCOMPtr.h"
#include "nsDebug.h"
#include "nsIPowerManagerService.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE, and with
// -D_NO_PPCINLINE the clib prototypes are the ones we call.
#include <proto/intuition.h>
#include <intuition/screens.h>
#include <utility/tagitem.h>

using namespace mozilla;

NS_IMPL_ISUPPORTS(WakeLockListenerMorphOS, nsIDOMMozWakeLockListener)

static StaticRefPtr<WakeLockListenerMorphOS> sInstance;

WakeLockListenerMorphOS::WakeLockListenerMorphOS()
  : mInhibitedScreen(nullptr)
  , mBlankerInhibited(false)
  , mActive(false)
  , mScreenClosed(false)
{
}

WakeLockListenerMorphOS::~WakeLockListenerMorphOS()
{
  ReleaseBlanker();
}

/* static */ void
WakeLockListenerMorphOS::Init()
{
  if (sInstance) {
    return;
  }

  nsCOMPtr<nsIPowerManagerService> powerManager =
    do_GetService(POWERMANAGERSERVICE_CONTRACTID);
  if (!powerManager) {
    NS_WARNING("Failed to retrieve PowerManagerService, blanker inhibition disabled");
    return;
  }

  RefPtr<WakeLockListenerMorphOS> listener = new WakeLockListenerMorphOS();
  if (NS_FAILED(powerManager->AddWakeLockListener(listener))) {
    return;
  }
  sInstance = listener.forget();
}

/* static */ void
WakeLockListenerMorphOS::Shutdown()
{
  if (!sInstance) {
    return;
  }

  RefPtr<WakeLockListenerMorphOS> listener = sInstance.forget();
  nsCOMPtr<nsIPowerManagerService> powerManager =
    do_GetService(POWERMANAGERSERVICE_CONTRACTID);
  if (powerManager) {
    powerManager->RemoveWakeLockListener(listener);
  }
  listener->ReleaseBlanker();
}

/* static */ void
WakeLockListenerMorphOS::SuspendForScreenClose()
{
  if (!sInstance) {
    return;
  }
  sInstance->mScreenClosed = true;
  sInstance->ReleaseBlanker();
}

/* static */ void
WakeLockListenerMorphOS::ResumeAfterScreenOpen()
{
  if (!sInstance) {
    return;
  }
  sInstance->mScreenClosed = false;
  if (sInstance->mActive) {
    sInstance->InhibitBlanker();
  }
}

void
WakeLockListenerMorphOS::InhibitBlanker()
{
  // SA_StopBlanker nests on Intuition's screen (intuition/screens.h), so
  // guard transitions strictly to never emit two TRUEs without a FALSE.
  if (mBlankerInhibited) {
    return;
  }

  struct Screen* screen = LockPubScreen(nullptr);
  if (!screen) {
    return;
  }

  SetAttrs(screen, SA_StopBlanker, TRUE, TAG_DONE);
  mInhibitedScreen = screen;
  mBlankerInhibited = true;
}

void
WakeLockListenerMorphOS::ReleaseBlanker()
{
  if (!mBlankerInhibited) {
    return;
  }

  if (mInhibitedScreen) {
    SetAttrs(mInhibitedScreen, SA_StopBlanker, FALSE, TAG_DONE);
    UnlockPubScreen(nullptr, mInhibitedScreen);
    mInhibitedScreen = nullptr;
  }
  mBlankerInhibited = false;
}

NS_IMETHODIMP
WakeLockListenerMorphOS::Callback(const nsAString& aTopic,
                                  const nsAString& aState)
{
  if (!sInstance) {
    return NS_OK;
  }

  if (!aTopic.EqualsLiteral("screen")) {
    return NS_OK;
  }

  if (aState.EqualsLiteral("locked-foreground")) {
    mActive = true;
    if (!mScreenClosed) {
      InhibitBlanker();
    }
  } else {
    mActive = false;
    ReleaseBlanker();
  }
  return NS_OK;
}
