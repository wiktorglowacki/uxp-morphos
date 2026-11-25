/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsMIMEInfoUnix.h"

#include "nsIFile.h"
#include "nsIURI.h"
#include "nsString.h"

#include <strings.h>

// SDK headers last: -D_NO_PPCINLINE keeps clib prototypes in place while
// ppcinline/openurl.h dispatches through a per-call local base pointer.
#include <proto/exec.h>
#include <libraries/openurl.h>
#include <utility/tagitem.h>
#define OPENURL_BASE_NAME openURLBase
#include <ppcinline/openurl.h>

static bool
IsInternalOrUnsafeScheme(const char* aScheme)
{
  if (!aScheme || !*aScheme) {
    return true;
  }
  return !strcasecmp(aScheme, "http") ||
         !strcasecmp(aScheme, "https") ||
         !strcasecmp(aScheme, "file") ||
         !strcasecmp(aScheme, "javascript") ||
         !strcasecmp(aScheme, "data") ||
         !strcasecmp(aScheme, "about") ||
         !strcasecmp(aScheme, "chrome") ||
         !strcasecmp(aScheme, "resource") ||
         !strcasecmp(aScheme, "view-source") ||
         !strcasecmp(aScheme, "blob") ||
         !strcasecmp(aScheme, "moz-extension");
}

bool
nsMIMEInfoUnix::HandlerExists(const char* aProtocolScheme)
{
  if (IsInternalOrUnsafeScheme(aProtocolScheme)) {
    return false;
  }
  struct Library* openURLBase = OpenLibrary(
    reinterpret_cast<CONST_STRPTR>("openurl.library"), 0);
  if (!openURLBase) {
    return false;
  }
  CloseLibrary(openURLBase);
  return true;
}

NS_IMETHODIMP
nsMIMEInfoUnix::GetHasDefaultHandler(bool* _retval)
{
  if (!_retval) {
    return NS_ERROR_NULL_POINTER;
  }

  if (mDefaultApplication) {
    return nsMIMEInfoImpl::GetHasDefaultHandler(_retval);
  }

  if (mClass == eProtocolInfo) {
    *_retval = HandlerExists(mSchemeOrType.get());
    if (*_retval && mDefaultAppDescription.IsEmpty()) {
      mDefaultAppDescription.AssignLiteral("OpenURL");
    }
    return NS_OK;
  }

  // Never advertise a default handler for raw binary streams so the download
  // dialog keeps "Save File" as the safe option.
  if (mSchemeOrType.LowerCaseEqualsLiteral("application/octet-stream") ||
      mSchemeOrType.LowerCaseEqualsLiteral("application/x-msdownload")) {
    *_retval = false;
    return NS_OK;
  }

  struct Library* wbBase = OpenLibrary(
    reinterpret_cast<CONST_STRPTR>("workbench.library"), 44);
  if (wbBase) {
    CloseLibrary(wbBase);
    *_retval = true;
    if (mDefaultAppDescription.IsEmpty()) {
      mDefaultAppDescription.AssignLiteral("Ambient");
    }
  } else {
    *_retval = false;
  }
  return NS_OK;
}

nsresult
nsMIMEInfoUnix::LoadUriInternal(nsIURI* aURI)
{
  if (!aURI) {
    return NS_ERROR_NULL_POINTER;
  }

  nsAutoCString scheme;
  if (NS_FAILED(aURI->GetScheme(scheme)) ||
      IsInternalOrUnsafeScheme(scheme.get())) {
    return NS_ERROR_FAILURE;
  }

  nsAutoCString spec;
  if (NS_FAILED(aURI->GetSpec(spec)) || spec.IsEmpty()) {
    return NS_ERROR_FAILURE;
  }

  struct Library* openURLBase = OpenLibrary(
    reinterpret_cast<CONST_STRPTR>("openurl.library"), 0);
  if (!openURLBase) {
    return NS_ERROR_NOT_AVAILABLE;
  }

  struct TagItem tags[] = { { TAG_DONE, 0 } };
  BOOL ok = URL_OpenA(
    reinterpret_cast<STRPTR>(const_cast<char*>(spec.get())), tags);
  CloseLibrary(openURLBase);
  return ok ? NS_OK : NS_ERROR_FAILURE;
}

nsresult
nsMIMEInfoUnix::LaunchDefaultWithFile(nsIFile* aFile)
{
  if (mDefaultApplication) {
    return nsMIMEInfoImpl::LaunchDefaultWithFile(aFile);
  }
  if (!aFile) {
    return NS_ERROR_NULL_POINTER;
  }
  return aFile->Launch();
}
