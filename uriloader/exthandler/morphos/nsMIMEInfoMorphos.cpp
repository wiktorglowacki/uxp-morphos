/* -*- Mode: C++; tab-width: 3; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * MorphOS flavour of the unix nsMIMEInfoUnix: the generic unix
 * nsOSHelperAppService is used (osdir == 'unix'), but its GNOME/GIO-based
 * MIME-info class is not compiled here.  This file defines the same class
 * without any desktop integration: no handler is known and launching the
 * default handler is unsupported until the MorphOS desktop integration
 * milestone (uriloader/exthandler/moz.build selects this file).
 */

#include "nsMIMEInfoUnix.h"

bool
nsMIMEInfoUnix::HandlerExists(const char* aProtocolScheme)
{
  return false;
}

NS_IMETHODIMP
nsMIMEInfoUnix::GetHasDefaultHandler(bool* _retval)
{
  *_retval = false;
  return NS_OK;
}

nsresult
nsMIMEInfoUnix::LoadUriInternal(nsIURI* aURI)
{
  return NS_ERROR_NOT_IMPLEMENTED;
}

nsresult
nsMIMEInfoUnix::LaunchDefaultWithFile(nsIFile* aFile)
{
  return NS_ERROR_NOT_IMPLEMENTED;
}
