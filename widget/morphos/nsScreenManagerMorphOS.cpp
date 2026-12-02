/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsScreenManagerMorphOS.h"

#include "nsDebug.h"
#include "nsScreenMorphOS.h"

NS_IMPL_ISUPPORTS(nsScreenManagerMorphOS, nsIScreenManager)

/* static */ nsScreenManagerMorphOS* nsScreenManagerMorphOS::sInstance = nullptr;

nsScreenManagerMorphOS::nsScreenManagerMorphOS()
{
  sInstance = this;
}

nsScreenManagerMorphOS::~nsScreenManagerMorphOS()
{
  if (sInstance == this) {
    sInstance = nullptr;
  }
}

/* static */ nsresult
nsScreenManagerMorphOS::RefreshScreens(struct Screen* aScreen)
{
  // Called from the app shell's native event drain: never create the service
  // here (that re-enters the service manager during startup).  If it was never
  // created there is nothing cached to refresh.
  if (sInstance && sInstance->mScreen) {
    static_cast<nsScreenMorphOS*>(sInstance->mScreen.get())
      ->RefreshAttributes(aScreen);
  }
  return NS_OK;
}

nsresult
nsScreenManagerMorphOS::EnsureInit()
{
  if (mScreen) {
    return NS_OK;
  }

  mScreen = new nsScreenMorphOS();
  return mScreen ? NS_OK : NS_ERROR_OUT_OF_MEMORY;
}

NS_IMETHODIMP
nsScreenManagerMorphOS::ScreenForRect(int32_t aX, int32_t aY, int32_t aWidth,
                                      int32_t aHeight, nsIScreen** aOutScreen)
{
  return GetPrimaryScreen(aOutScreen);
}

NS_IMETHODIMP
nsScreenManagerMorphOS::ScreenForId(uint32_t aId, nsIScreen** aOutScreen)
{
  nsresult rv = EnsureInit();
  NS_ENSURE_SUCCESS(rv, rv);

  uint32_t id;
  if (NS_FAILED(mScreen->GetId(&id)) || id != aId) {
    return NS_ERROR_FAILURE;
  }

  NS_IF_ADDREF(*aOutScreen = mScreen);
  return NS_OK;
}

NS_IMETHODIMP
nsScreenManagerMorphOS::GetPrimaryScreen(nsIScreen** aPrimaryScreen)
{
  nsresult rv = EnsureInit();
  NS_ENSURE_SUCCESS(rv, rv);

  NS_IF_ADDREF(*aPrimaryScreen = mScreen);
  return NS_OK;
}

NS_IMETHODIMP
nsScreenManagerMorphOS::GetNumberOfScreens(uint32_t* aNumberOfScreens)
{
  *aNumberOfScreens = 1;
  return NS_OK;
}

NS_IMETHODIMP
nsScreenManagerMorphOS::GetSystemDefaultScale(float* aDefaultScale)
{
  *aDefaultScale = 1.0f;
  return NS_OK;
}

NS_IMETHODIMP
nsScreenManagerMorphOS::ScreenForNativeWidget(void* aWidget,
                                              nsIScreen** outScreen)
{
  return GetPrimaryScreen(outScreen);
}
