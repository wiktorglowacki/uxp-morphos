/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsSound.h"

#include <proto/intuition.h>

NS_IMPL_ISUPPORTS(nsSound, nsISound)

nsSound::nsSound()
{
}

nsSound::~nsSound()
{
}

NS_IMETHODIMP
nsSound::Play(nsIURL* aURL)
{
  return NS_OK;
}

NS_IMETHODIMP
nsSound::PlaySystemSound(const nsAString& aSoundAlias)
{
  return NS_OK;
}

NS_IMETHODIMP
nsSound::Beep()
{
  DisplayBeep(nullptr);
  return NS_OK;
}

NS_IMETHODIMP
nsSound::Init()
{
  return NS_OK;
}

NS_IMETHODIMP
nsSound::PlayEventSound(uint32_t aEventId)
{
  return NS_OK;
}
