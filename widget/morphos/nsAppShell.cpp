/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsAppShell.h"

#include "mozilla/MathAlgorithms.h"
#include "mozilla/Unused.h"
#include "nsScreenManagerMorphOS.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsWindow.h"
#include "WakeLockListenerMorphOS.h"

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE, and the exec
// prototypes are the ones -D_NO_PPCINLINE leaves in place.
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/screennotify.h>
#include <exec/ports.h>
#include <devices/inputevent.h>
#include <intuition/intuition.h>
#include <libraries/screennotify.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>

using namespace mozilla;

static struct Message sWakeMsg;
static struct Message sPaintMsg;

/* static */ nsAppShell* nsAppShell::sInstance = nullptr;

nsAppShell::nsAppShell()
  : mIDCMPPort(nullptr)
  , mWakePort(nullptr)
  , mWorkbenchPort(nullptr)
  , mSignalMask(0)
  , mScreenNotifyPort(nullptr)
  , mPubScreenClient(nullptr)
  , mWorkbenchClient(nullptr)
  , mWakePending(false)
  , mPaintPending(false)
  , mPaintRequested(false)
  , mWakeCount(0)
  , mPaintCount(0)
  , mIdcmpCount(0)
  , mWakeCountAtTrace(0)
  , mPaintCountAtTrace(0)
  , mTraceWindowStart(0)
{
}

nsAppShell::~nsAppShell()
{
  WakeLockListenerMorphOS::Shutdown();

  if (sInstance == this) {
    sInstance = nullptr;
  }

  // Answer anything still queued so that no message node outlives the ports;
  // replying an IntuiMessage hands it back to Intuition.
  struct Message* message;
  if (mWakePort) {
    while ((message = GetMsg(mWakePort))) {
      ReplyMsg(message);
    }
    DeleteMsgPort(mWakePort);
    mWakePort = nullptr;
  }
  if (mIDCMPPort) {
    while ((message = GetMsg(mIDCMPPort))) {
      ReplyMsg(message);
    }
    DeleteMsgPort(mIDCMPPort);
    mIDCMPPort = nullptr;
  }
  if (mWorkbenchPort) {
    while ((message = GetMsg(mWorkbenchPort))) {
      ReplyMsg(message);
    }
    DeleteMsgPort(mWorkbenchPort);
    mWorkbenchPort = nullptr;
  }

  // Clients first so no new notification can arrive while we tear the port
  // down; screennotify.library owns the message nodes it queued.  The Rem*
  // calls can fail while the library holds its list semaphore (another client
  // being notified), so drain and retry briefly instead of leaving a dangling
  // port behind.
  auto drainScreenNotify = [this]() {
    if (!mScreenNotifyPort) {
      return;
    }
    struct Message* msg;
    while ((msg = GetMsg(mScreenNotifyPort))) {
      ReplyMsg(msg);
    }
  };
  drainScreenNotify();
  if (mPubScreenClient) {
    int tries = 0;
    while (!RemPubScreenClient(mPubScreenClient) && ++tries < 100) {
      drainScreenNotify();
      Delay(1);
    }
    mPubScreenClient = nullptr;
  }
  if (mWorkbenchClient) {
    int tries = 0;
    while (!RemWorkbenchClient(mWorkbenchClient) && ++tries < 100) {
      drainScreenNotify();
      Delay(1);
    }
    mWorkbenchClient = nullptr;
  }
  if (mScreenNotifyPort) {
    drainScreenNotify();
    DeleteMsgPort(mScreenNotifyPort);
    mScreenNotifyPort = nullptr;
  }
}

nsresult
nsAppShell::Init()
{
  MorphOSStage(47, 0);
  mIDCMPPort = CreateMsgPort();
  mWakePort = CreateMsgPort();
  if (!mIDCMPPort || !mWakePort) {
    if (mWakePort) {
      DeleteMsgPort(mWakePort);
      mWakePort = nullptr;
    }
    if (mIDCMPPort) {
      DeleteMsgPort(mIDCMPPort);
      mIDCMPPort = nullptr;
    }
    return NS_ERROR_OUT_OF_MEMORY;
  }

  // Screen Prefs mode changes close and reopen the public/Workbench screen;
  // these clients make that observable so the cached screen attributes can be
  // refreshed.  The library is auto-opened by libnix like every other
  // standard MorphOS library.
  mScreenNotifyPort = CreateMsgPort();
  if (mScreenNotifyPort) {
    mPubScreenClient = AddPubScreenClient(mScreenNotifyPort, 0);
    mWorkbenchClient = AddWorkbenchClient(mScreenNotifyPort, 0);
  }

  mWorkbenchPort = CreateMsgPort();

  mSignalMask = (1UL << mIDCMPPort->mp_SigBit) | (1UL << mWakePort->mp_SigBit);
  if (mWorkbenchPort) {
    mSignalMask |= (1UL << mWorkbenchPort->mp_SigBit);
  }
  if (mScreenNotifyPort) {
    mSignalMask |= (1UL << mScreenNotifyPort->mp_SigBit);
  }
  sInstance = this;

  MorphOSStage(48, 0);
  nsresult rv = nsBaseAppShell::Init();
  if (NS_SUCCEEDED(rv)) {
    WakeLockListenerMorphOS::Init();
  }
  return rv;
}

void
nsAppShell::ScheduleNativeEventCallback()
{
  ++mWakeCount;
  if (!mWakePort) {
    return;
  }

  // One message in flight is enough: the loop runs NativeEventCallback() for
  // every drain, and nsBaseAppShell::OnDispatchedEvent() already coalesces the
  // calls that arrive while the message is queued.
  if (mWakePending.exchange(true)) {
    return;
  }
  PutMsg(mWakePort, &sWakeMsg);
}

void
nsAppShell::SchedulePaint()
{
  if (!mWakePort) {
    return;
  }

  mPaintRequested = true;
  if (!mPaintPending.exchange(true)) {
    PutMsg(mWakePort, &sPaintMsg);
  }
}

bool
nsAppShell::ProcessNextNativeEvent(bool aMayWait)
{
  bool handled = false;

  for (;;) {
    // GetMsg() does not clear a port's signal bit; only Wait() and SetSignal()
    // do.  A bit left set by an earlier, non-blocking drain made the next
    // Wait() return at once with both ports empty, and nsBaseAppShell answers
    // "nothing handled while waiting" with DispatchDummyEvent(), whose
    // dispatch schedules the next wake -- that closed loop was the
    // appshell-wake storm.  Clearing the bits here cannot lose a message:
    // whatever was queued before the drain is still in the port list and
    // GetMsg() finds it, and whatever is queued after the drain sets its bit,
    // which unblocks the Wait() below.
    SetSignal(0, mSignalMask);

    if (DrainWakePort()) {
      // A ScheduleNativeEventCallback() wake-up is the native event the base
      // class expects: run the pending Gecko events now.
      NativeEventCallback();
      handled = true;
    }

    if (DrainIDCMPPort()) {
      ++mIdcmpCount;
      handled = true;
    }

    if (DrainScreenNotifyPort()) {
      handled = true;
    }

    if (DrainWorkbenchPort()) {
      handled = true;
    }

    if (handled || !aMayWait || mPaintRequested) {
      break;
    }

    // Both ports are empty.  Any PutMsg() after this point sets its port's
    // signal bit, so it cannot be missed.
    Wait(mSignalMask);
  }

  // Paint only when something asked for it: an unrelated wake must not drag a
  // repaint along, and a paint must not re-run this pass in a loop.
  if (mPaintRequested.exchange(false)) {
    ++mPaintCount;
    nsWindow::PaintDirtyWindows();
  }

  TraceRates();

  return handled;
}

bool
nsAppShell::DrainWakePort()
{
  bool needGeckoEvents = false;

  struct Message* message;
  while ((message = GetMsg(mWakePort))) {
    // sWakeMsg and sPaintMsg are self-owned (mn_ReplyPort == nullptr);
    // GetMsg() already unlinked them, so do not call ReplyMsg() after
    // clearing the pending flags.
    if (message == &sPaintMsg) {
      mPaintPending = false;
    } else {
      MOZ_ASSERT(message == &sWakeMsg);
      mWakePending = false;
      needGeckoEvents = true;
    }
  }

  return needGeckoEvents;
}

bool
nsAppShell::DrainIDCMPPort()
{
  bool handled = false;
  const UWORD kMouseButtonMask =
    IEQUALIFIER_LEFTBUTTON | IEQUALIFIER_RBUTTON | IEQUALIFIER_MIDBUTTON;
  bool hasPendingMove = false;
  struct IntuiMessage pendingMove = {};
  RefPtr<nsWindow> pendingMoveWindow;

  auto flushPendingMove = [&]() {
    if (!hasPendingMove) {
      return;
    }
    hasPendingMove = false;
    RefPtr<nsWindow> window = pendingMoveWindow.forget();
    if (window) {
      window->OnIDCMPMessage(&pendingMove);
    }
  };

  const PRIntervalTime start = PR_IntervalNow();
  struct Message* message;
  while ((message = GetMsg(mIDCMPPort))) {
    struct IntuiMessage intuiMessage =
      *reinterpret_cast<struct IntuiMessage*>(message);
    RefPtr<nsWindow> window = nsWindow::FindWindow(intuiMessage.IDCMPWindow);
    // A callback can close the native window and release its widget owner.
    ReplyMsg(message);
    handled = true;

    if (intuiMessage.Class == IDCMP_MOUSEMOVE) {
      if (hasPendingMove &&
          (pendingMove.IDCMPWindow != intuiMessage.IDCMPWindow ||
           ((pendingMove.Qualifier ^ intuiMessage.Qualifier) & kMouseButtonMask) != 0)) {
        flushPendingMove();
      }
      pendingMove = intuiMessage;
      pendingMoveWindow = window.forget();
      hasPendingMove = true;
    } else {
      flushPendingMove();
      if (window) {
        window->OnIDCMPMessage(&intuiMessage);
      }
    }

    // Let pending paints and Gecko events run even if native input keeps arriving.
    if (PR_IntervalNow() - start >= PR_MillisecondsToInterval(10)) {
      break;
    }
  }

  flushPendingMove();

  return handled;
}

bool
nsAppShell::DrainScreenNotifyPort()
{
  if (!mScreenNotifyPort) {
    return false;
  }

  bool handled = false;
  bool opened = false;
  struct Message* message;
  while ((message = GetMsg(mScreenNotifyPort))) {
    struct ScreenNotifyMessage* notify =
      reinterpret_cast<struct ScreenNotifyMessage*>(message);
    // A public-screen close sends PRIVATESCREEN/WORKBENCH with a null value
    // before the screen goes away and waits for the reply; do not lock it
    // then.  Only an open (PUBLICSCREEN, or WORKBENCH with a value) can
    // change the attributes we cache.
    if (notify->snm_Type == SCREENNOTIFY_TYPE_PUBLICSCREEN ||
        (notify->snm_Type == SCREENNOTIFY_TYPE_WORKBENCH && notify->snm_Value)) {
      opened = true;
    }
    ReplyMsg(message);
    handled = true;
  }

  if (opened) {
    // Open of the public/Workbench screen: the geometry and depth may have
    // changed underneath us, re-read them into the cached screen.
    nsScreenManagerMorphOS::RefreshScreens();
  }

  return handled;
}

bool
nsAppShell::DrainWorkbenchPort()
{
  if (!mWorkbenchPort) {
    return false;
  }

  bool handled = false;
  struct Message* message;
  while ((message = GetMsg(mWorkbenchPort))) {
    struct AppMessage* appMsg = reinterpret_cast<struct AppMessage*>(message);
    const UWORD type = appMsg->am_Type;
    void* userData = reinterpret_cast<void*>(appMsg->am_UserData);
    const int32_t mouseX = appMsg->am_MouseX;
    const int32_t mouseY = appMsg->am_MouseY;

    // Extract paths before ReplyMsg: Workbench owns the locks and arg strings.
    nsTArray<nsCString> paths;
    if (appMsg->am_NumArgs > 0 && appMsg->am_ArgList) {
      for (LONG i = 0; i < appMsg->am_NumArgs; ++i) {
        const struct WBArg& arg = appMsg->am_ArgList[i];
        char buf[1024];
        buf[0] = '\0';
        if (arg.wa_Lock) {
          if (!NameFromLock(arg.wa_Lock, reinterpret_cast<STRPTR>(buf),
                            sizeof(buf))) {
            continue;
          }
          if (arg.wa_Name && arg.wa_Name[0] != '\0') {
            if (!AddPart(reinterpret_cast<STRPTR>(buf),
                         reinterpret_cast<CONST_STRPTR>(arg.wa_Name),
                         sizeof(buf))) {
              continue;
            }
          }
          if (buf[0] != '\0') {
            paths.AppendElement(nsCString(buf));
          }
        } else if (arg.wa_Name && arg.wa_Name[0] != '\0') {
          paths.AppendElement(
            nsCString(reinterpret_cast<const char*>(arg.wa_Name)));
        }
      }
    }

    ReplyMsg(message);
    handled = true;

    RefPtr<nsWindow> window = nsWindow::FindWindowByPtr(userData);
    if (!window) {
      continue;
    }

    if (type == AMTYPE_APPICON) {
      window->OnAppIconActivated(paths);
    } else if ((type == AMTYPE_APPWINDOW || type == AMTYPE_APPWINDOWZONE) &&
               !paths.IsEmpty()) {
      window->HandleAmbientDrop(mouseX, mouseY, paths);
    }
  }

  return handled;
}

void
nsAppShell::TraceRates()
{
  PRIntervalTime now = PR_IntervalNow();
  if (!mTraceWindowStart) {
    mTraceWindowStart = now;
    return;
  }
  if (PR_IntervalToSeconds(now - mTraceWindowStart) < 1) {
    return;
  }

  uint32_t wakes = mWakeCount;
  MorphOSTrace("appshell-rate wake=%u paint=%u idcmp=%u",
               (unsigned)(wakes - mWakeCountAtTrace),
               (unsigned)(mPaintCount - mPaintCountAtTrace),
               (unsigned)mIdcmpCount);
  mWakeCountAtTrace = wakes;
  mPaintCountAtTrace = mPaintCount;
  mIdcmpCount = 0;
  mTraceWindowStart = now;
}
