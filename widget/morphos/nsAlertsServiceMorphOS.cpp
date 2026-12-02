/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsAlertsServiceMorphOS.h"

#include "nsComponentManagerUtils.h"
#include "nsCOMPtr.h"
#include "nsIObserver.h"
#include "nsReadableUtils.h"
#include "nsString.h"

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE, and private
// sMagicBeaconBase keeps libauto's _CSTP_init_MagicBeaconBase out of the link.
#include <exec/types.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <libraries/magicbeacon.h>

static struct Library* sMagicBeaconBase = nullptr;
static APTR sBeaconHandle = nullptr;

#define MAGICBEACON_BASE_NAME sMagicBeaconBase
#include <ppcinline/magicbeacon.h>

NS_IMPL_ISUPPORTS(nsAlertsServiceMorphOS, nsIAlertsService)

namespace {

static bool
EnsureRegistered()
{
  if (sBeaconHandle) {
    return true;
  }
  if (!sMagicBeaconBase) {
    sMagicBeaconBase =
      OpenLibrary(reinterpret_cast<CONST_STRPTR>(MAGICBEACON_NAME), 0);
    if (!sMagicBeaconBase) {
      return false;
    }
  }

  // shortcut: one-way beacons without click-back observer; add
  // MAGICBEACON_APPLICATIONSIGNALNUMBER if click-through is requested.
  struct TagItem regTags[] = {
    { MAGICBEACON_APPLICATIONNAME, reinterpret_cast<ULONG>("BlueFox") },
    { TAG_DONE, 0 }
  };
  sBeaconHandle = MagicBeacon_ApplicationRegisterTagList(regTags);
  if (!sBeaconHandle) {
    CloseLibrary(sMagicBeaconBase);
    sMagicBeaconBase = nullptr;
    return false;
  }
  return true;
}

static void
AppendSanitizedUtf8(const nsAString& aSrc, nsCString& aOut)
{
  if (aSrc.IsEmpty()) {
    return;
  }
  nsAutoCString utf8;
  CopyUTF16toUTF8(aSrc, utf8);
  const char* p = utf8.BeginReading();
  const char* end = utf8.EndReading();
  for (; p < end; ++p) {
    unsigned char ch = static_cast<unsigned char>(*p);
    if (ch == '\033' || ch == 0x7F ||
        (ch < 0x20 && ch != '\n' && ch != '\r' && ch != '\t')) {
      continue;
    }
    if (ch == '\r') {
      if (p + 1 < end && p[1] == '\n') {
        ++p;
      }
      aOut.Append('\n');
    } else {
      aOut.Append(*p);
    }
  }
}

} // namespace

/* static */ void
nsAlertsServiceMorphOS::Shutdown()
{
  if (sBeaconHandle && sMagicBeaconBase) {
    MagicBeacon_ApplicationUnregister(sBeaconHandle);
    sBeaconHandle = nullptr;
  }
  if (sMagicBeaconBase) {
    CloseLibrary(sMagicBeaconBase);
    sMagicBeaconBase = nullptr;
  }
}

NS_IMETHODIMP
nsAlertsServiceMorphOS::ShowPersistentNotification(
  const nsAString& aPersistentData,
  nsIAlertNotification* aAlert,
  nsIObserver* aAlertListener)
{
  return ShowAlert(aAlert, aAlertListener);
}

NS_IMETHODIMP
nsAlertsServiceMorphOS::ShowAlert(nsIAlertNotification* aAlert,
                                  nsIObserver* aAlertListener)
{
  NS_ENSURE_ARG(aAlert);

  if (!EnsureRegistered()) {
    return NS_ERROR_FAILURE;
  }

  nsAutoString title;
  nsAutoString text;
  nsAutoString cookie;
  aAlert->GetTitle(title);
  aAlert->GetText(text);
  aAlert->GetCookie(cookie);

  nsAutoCString titleUtf8;
  nsAutoCString textUtf8;
  AppendSanitizedUtf8(title, titleUtf8);
  AppendSanitizedUtf8(text, textUtf8);
  titleUtf8.Trim(" \t\n");
  textUtf8.Trim(" \t\n");

  nsAutoCString msgUtf8;
  if (!titleUtf8.IsEmpty() && !textUtf8.IsEmpty()) {
    msgUtf8.Assign(titleUtf8);
    msgUtf8.AppendLiteral(": ");
    msgUtf8.Append(textUtf8);
  } else if (!titleUtf8.IsEmpty()) {
    msgUtf8.Assign(titleUtf8);
  } else if (!textUtf8.IsEmpty()) {
    msgUtf8.Assign(textUtf8);
  } else {
    msgUtf8.AssignLiteral("BlueFox");
  }

  struct TagItem sendTags[] = {
    { MAGICBEACON_NOTIFICATIONNAME,
      reinterpret_cast<ULONG>(MBN_WEBNOTIFICATION) },
    { MAGICBEACON_MESSAGE_UTF8, reinterpret_cast<ULONG>(msgUtf8.get()) },
    { MAGICBEACON_WAITFORRESULT, FALSE },
    { TAG_DONE, 0 }
  };

  IPTR err = MagicBeacon_BeaconSendTagList(sBeaconHandle, sendTags);
  if (err != MAGICBEACON_ERROR_NOERROR) {
    return NS_ERROR_FAILURE;
  }

  if (aAlertListener) {
    aAlertListener->Observe(nullptr, "alertshow", cookie.get());
    aAlertListener->Observe(nullptr, "alertfinished", cookie.get());
  }
  return NS_OK;
}

NS_IMETHODIMP
nsAlertsServiceMorphOS::ShowAlertNotification(const nsAString& aImageUrl,
                                              const nsAString& aAlertTitle,
                                              const nsAString& aAlertText,
                                              bool aAlertTextClickable,
                                              const nsAString& aAlertCookie,
                                              nsIObserver* aAlertListener,
                                              const nsAString& aAlertName,
                                              const nsAString& aBidi,
                                              const nsAString& aLang,
                                              const nsAString& aData,
                                              nsIPrincipal* aPrincipal,
                                              bool aInPrivateBrowsing,
                                              bool aRequireInteraction)
{
  nsCOMPtr<nsIAlertNotification> alert =
    do_CreateInstance(ALERT_NOTIFICATION_CONTRACTID);
  NS_ENSURE_TRUE(alert, NS_ERROR_FAILURE);
  nsresult rv = alert->Init(aAlertName, aImageUrl, aAlertTitle, aAlertText,
                            aAlertTextClickable, aAlertCookie, aBidi, aLang,
                            aData, aPrincipal, aInPrivateBrowsing,
                            aRequireInteraction);
  NS_ENSURE_SUCCESS(rv, rv);
  return ShowAlert(alert, aAlertListener);
}

NS_IMETHODIMP
nsAlertsServiceMorphOS::CloseAlert(const nsAString& aAlertName,
                                   nsIPrincipal* aPrincipal)
{
  return NS_OK;
}
