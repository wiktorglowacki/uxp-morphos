/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsAlertsServiceMorphOS.h"
#include "nsAppShell.h"

#include "MorphOSMUI.h"
#include "mozilla/MathAlgorithms.h"
#include "mozilla/Unused.h"
#include "nsCDefaultURIFixup.h"
#include "nsCOMPtr.h"
#include "nsIAppStartup.h"
#include "nsIBaseWindow.h"
#include "nsIBrowserDOMWindow.h"
#include "nsIDocShellTreeItem.h"
#include "nsIDocShellTreeOwner.h"
#include "nsIDOMChromeWindow.h"
#include "nsIFile.h"
#include "nsIInterfaceRequestorUtils.h"
#include "nsIURI.h"
#include "nsIURIFixup.h"
#include "nsIWebNavigation.h"
#include "nsIWindowMediator.h"
#include "nsNetUtil.h"
#include "nsPIDOMWindow.h"
#include "nsScreenManagerMorphOS.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsToolkitCompsCID.h"
#include "nsWindow.h"
#include "WakeLockListenerMorphOS.h"
#include "WindowGPUMorphOS.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// SDK headers last: exec/types.h defines NULL/TRUE/FALSE, and the exec
// prototypes are the ones -D_NO_PPCINLINE leaves in place.
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <exec/ports.h>
#include <devices/inputevent.h>
#include <intuition/intuition.h>
#include <libraries/screennotify.h>
#define SCREENNOTIFY_BASE_NAME screenNotifyBase
#include <ppcinline/screennotify.h>
#include <rexx/errors.h>
#include <rexx/storage.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>
#include "MorphOSRemote.h"

using namespace mozilla;

static struct Message sWakeMsg;
static struct Message sPaintMsg;

/* static */ nsAppShell* nsAppShell::sInstance = nullptr;

nsAppShell::nsAppShell()
  : mIDCMPPort(nullptr)
  , mWakePort(nullptr)
  , mWorkbenchPort(nullptr)
  , mRemotePort(nullptr)
  , mARexxPort(nullptr)
  , mSignalMask(0)
  , mMuiSignals(0)
  , mScreenNotifyBase(nullptr)
  , mScreenNotifyPort(nullptr)
  , mPubScreenClient(nullptr)
  , mWorkbenchClient(nullptr)
  , mWakePending(false)
  , mPaintPending(false)
  , mPaintRequested(false)
  , mBreakQuitRequested(false)
  , mWakeCount(0)
  , mPaintCount(0)
  , mIdcmpCount(0)
  , mWakeCountAtTrace(0)
  , mPaintCountAtTrace(0)
  , mTraceWindowStart(0)
{
  mRemotePortName[0] = '\0';
  mARexxPortName[0] = '\0';
}

void
nsAppShell::ClosePublicPorts()
{
  struct Message* message;
  if (mRemotePort) {
    struct MsgPort* port = mRemotePort;
    mRemotePort = nullptr;
    mSignalMask &= ~(1UL << port->mp_SigBit);
    Forbid();
    RemPort(port);
    Permit();
    while ((message = GetMsg(port))) {
      ReplyMsg(message);
    }
    DeleteMsgPort(port);
  }
  if (mARexxPort) {
    struct MsgPort* port = mARexxPort;
    mARexxPort = nullptr;
    mSignalMask &= ~(1UL << port->mp_SigBit);
    Forbid();
    RemPort(port);
    Permit();
    while ((message = GetMsg(port))) {
      if (message->mn_Length >= sizeof(struct RexxMsg)) {
        struct RexxMsg* rmsg = reinterpret_cast<struct RexxMsg*>(message);
        rmsg->rm_Result1 = RC_FATAL;
        rmsg->rm_Result2 = 0;
      }
      ReplyMsg(message);
    }
    DeleteMsgPort(port);
  }
}

void
nsAppShell::ReleaseResourcesAtExit()
{
  if (sInstance) {
    sInstance->ReleaseResources();
  }
}

NS_IMETHODIMP
nsAppShell::Exit(void)
{
  ClosePublicPorts();
  return nsBaseAppShell::Exit();
}

void
nsAppShell::ReleaseResources()
{
  // Close any remaining native windows, AppIcons, AppWindows, overlays, and
  // GPU surfaces first so nothing references our ports or tinygl.library.
  nsWindow::CloseAllAtExit();

  mozilla::widget::MorphOSMUI::Shutdown();
  mMuiSignals = 0;

  nsAlertsServiceMorphOS::Shutdown();
  WakeLockListenerMorphOS::Shutdown();

  // Answer anything still queued so that no message node outlives the ports;
  // replying an IntuiMessage hands it back to Intuition.
  ClosePublicPorts();

  struct Message* message;
  if (mWakePort) {
    Forbid();
    struct MsgPort* port = mWakePort;
    mWakePort = nullptr;
    Permit();
    if (port) {
      mSignalMask &= ~(1UL << port->mp_SigBit);
      while ((message = GetMsg(port))) {
        if (message == &sPaintMsg) {
          mPaintPending = false;
        } else if (message == &sWakeMsg) {
          mWakePending = false;
        } else {
          ReplyMsg(message);
        }
      }
      DeleteMsgPort(port);
    }
  }
  if (mIDCMPPort) {
    struct MsgPort* port = mIDCMPPort;
    mIDCMPPort = nullptr;
    mSignalMask &= ~(1UL << port->mp_SigBit);
    while ((message = GetMsg(port))) {
      ReplyMsg(message);
    }
    DeleteMsgPort(port);
  }
  if (mWorkbenchPort) {
    struct MsgPort* port = mWorkbenchPort;
    mWorkbenchPort = nullptr;
    mSignalMask &= ~(1UL << port->mp_SigBit);
    while ((message = GetMsg(port))) {
      ReplyMsg(message);
    }
    DeleteMsgPort(port);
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
  if (mScreenNotifyBase) {
    struct Library* screenNotifyBase = mScreenNotifyBase;
    if (mPubScreenClient) {
      bool removed = false;
      int tries = 0;
      while (!(removed = RemPubScreenClient(mPubScreenClient)) && ++tries < 100) {
        drainScreenNotify();
        Delay(1);
      }
      if (removed) {
        mPubScreenClient = nullptr;
      }
    }
    if (mWorkbenchClient) {
      bool removed = false;
      int tries = 0;
      while (!(removed = RemWorkbenchClient(mWorkbenchClient)) && ++tries < 100) {
        drainScreenNotify();
        Delay(1);
      }
      if (removed) {
        mWorkbenchClient = nullptr;
      }
    }
  }
  if (!mPubScreenClient && !mWorkbenchClient) {
    if (mScreenNotifyPort) {
      drainScreenNotify();
      mSignalMask &= ~(1UL << mScreenNotifyPort->mp_SigBit);
      DeleteMsgPort(mScreenNotifyPort);
      mScreenNotifyPort = nullptr;
    }
    if (mScreenNotifyBase) {
      CloseLibrary(mScreenNotifyBase);
      mScreenNotifyBase = nullptr;
    }
  }

  mSignalMask = 0;

  // Clear any pending Ctrl-C break signal so it does not abort a parent
  // MorphOS Shell script after BlueFox exits.
  SetSignal(0, SIGBREAKF_CTRL_C);

  mozilla::widget::WindowGPU::Shutdown();
}

nsAppShell::~nsAppShell()
{
  ReleaseResources();

  if (sInstance == this) {
    sInstance = nullptr;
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
  // refreshed.  Open lazily so missing screennotify.library is non-fatal.
  mScreenNotifyBase =
    OpenLibrary(reinterpret_cast<CONST_STRPTR>("screennotify.library"), 1);
  if (mScreenNotifyBase) {
    mScreenNotifyPort = CreateMsgPort();
    if (mScreenNotifyPort) {
      struct Library* screenNotifyBase = mScreenNotifyBase;
      mPubScreenClient = AddPubScreenClient(mScreenNotifyPort, 0);
      mWorkbenchClient = AddWorkbenchClient(mScreenNotifyPort, 0);
    } else {
      CloseLibrary(mScreenNotifyBase);
      mScreenNotifyBase = nullptr;
    }
  }

  mWorkbenchPort = CreateMsgPort();

  // Publish single-instance remote port only if no primary instance owns it
  // (keeps -no-remote secondary instances safe).
  if (struct MsgPort* candidate = CreateMsgPort()) {
    snprintf(mRemotePortName, sizeof(mRemotePortName), "%s",
             MORPHOS_REMOTE_PORT_NAME);
    Forbid();
    if (!FindPort(reinterpret_cast<CONST_STRPTR>(mRemotePortName))) {
      candidate->mp_Node.ln_Name = mRemotePortName;
      candidate->mp_Node.ln_Pri = 0;
      AddPort(candidate);
      mRemotePort = candidate;
      candidate = nullptr;
    }
    Permit();
    if (candidate) {
      DeleteMsgPort(candidate);
    }
  }

  mozilla::widget::MorphOSMUIEventCallbacks muiCallbacks;
  muiCallbacks.onQuit = &nsAppShell::OnMUIQuit;
  muiCallbacks.onIconifiedChanged = &nsAppShell::OnMUIIconifiedChanged;
  muiCallbacks.onSignalsInvalidated = &nsAppShell::OnMUISignalsInvalidated;
  mozilla::widget::MorphOSMUI::Init(muiCallbacks);

  // When MUI is active it owns the BLUEFOX.1 (or BLUEFOX.2...) ARexx port;
  // only create a manual fallback port when MUI is disabled or unavailable.
  if (!mozilla::widget::MorphOSMUI::IsActive()) {
    if (struct MsgPort* candidate = CreateMsgPort()) {
      memcpy(mARexxPortName, "BLUEFOX.1", 10);
      Forbid();
      for (int idx = 1; idx <= 9; ++idx) {
        mARexxPortName[8] = static_cast<char>('0' + idx);
        if (!FindPort(reinterpret_cast<CONST_STRPTR>(mARexxPortName))) {
          candidate->mp_Node.ln_Name = mARexxPortName;
          candidate->mp_Node.ln_Pri = 0;
          AddPort(candidate);
          mARexxPort = candidate;
          candidate = nullptr;
          break;
        }
      }
      Permit();
      if (candidate) {
        DeleteMsgPort(candidate);
      }
    }
  }

  mSignalMask = (1UL << mIDCMPPort->mp_SigBit) | (1UL << mWakePort->mp_SigBit);
  if (mWorkbenchPort) {
    mSignalMask |= (1UL << mWorkbenchPort->mp_SigBit);
  }
  if (mScreenNotifyPort) {
    mSignalMask |= (1UL << mScreenNotifyPort->mp_SigBit);
  }
  if (mRemotePort) {
    mSignalMask |= (1UL << mRemotePort->mp_SigBit);
  }
  if (mARexxPort) {
    mSignalMask |= (1UL << mARexxPort->mp_SigBit);
  }
  sInstance = this;
  // Release builds fast-exit without running ~nsAppShell(); ensure Exec ports,
  // screennotify clients, and tinygl.library are released on exit().
  static const bool sAtExit = atexit(ReleaseResourcesAtExit) == 0;
  (void)sAtExit;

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
  // Serialize against ReleaseResources() clearing and deleting mWakePort.
  Forbid();
  struct MsgPort* port = mWakePort;
  if (port) {
    PutMsg(port, &sWakeMsg);
  } else {
    mWakePending = false;
  }
  Permit();
}

void
nsAppShell::SchedulePaint()
{
  if (!mWakePort) {
    return;
  }

  mPaintRequested = true;
  if (!mPaintPending.exchange(true)) {
    Forbid();
    struct MsgPort* port = mWakePort;
    if (port) {
      PutMsg(port, &sPaintMsg);
    } else {
      mPaintPending = false;
    }
    Permit();
  }
}

bool
nsAppShell::ProcessNextNativeEvent(bool aMayWait)
{
  bool handled = false;
  ULONG muiReceived = 0;

  for (;;) {
    // GetMsg() does not clear a port's signal bit; only Wait() and SetSignal()
    // do.  A bit left set by an earlier, non-blocking drain made the next
    // Wait() return at once with both ports empty, and nsBaseAppShell answers
    // "nothing handled while waiting" with DispatchDummyEvent(), whose
    // dispatch schedules the next wake -- that closed loop was the
    // appshell-wake storm.  Clearing the bits here cannot lose a message:
    // whatever was queued before the drain is still in the port list and
    // GetMsg() finds it, and whatever is queued after the drain sets its bit,
    // which unblocks the Wait() below.  Never clear mMuiSignals here: MUI owns
    // those signal bits.
    ULONG pending = SetSignal(0, mSignalMask | SIGBREAKF_CTRL_C);
    if (pending & SIGBREAKF_CTRL_C) {
      HandleBreakQuit();
      handled = true;
    }

    if (DrainWakePort()) {
      // A ScheduleNativeEventCallback() wake-up is the native event the base
      // class expects: run the pending Gecko events now.
      NativeEventCallback();
      handled = true;
    }

    if (mMuiSignals) {
      muiReceived |= SetSignal(0, mMuiSignals) & mMuiSignals;
    }
    if (DrainMUI(muiReceived)) {
      handled = true;
    }
    muiReceived = 0;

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

    if (DrainRemotePort()) {
      handled = true;
    }

    if (DrainARexxPort()) {
      handled = true;
    }

    if (handled || !aMayWait || mPaintRequested) {
      break;
    }

    // All ports are empty.  Any PutMsg() after this point sets its port's
    // signal bit, so it cannot be missed.
    ULONG received = Wait(mSignalMask | mMuiSignals | SIGBREAKF_CTRL_C);
    muiReceived = received & mMuiSignals;
    if (received & SIGBREAKF_CTRL_C) {
      HandleBreakQuit();
      handled = true;
    }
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

/* static */ void
nsAppShell::OnMUIQuit()
{
  if (sInstance) {
    sInstance->HandleRemoteQuit();
  }
}

/* static */ void
nsAppShell::OnMUIIconifiedChanged(bool aIconified)
{
  nsWindow::OnMUIIconifiedChanged(aIconified);
}

/* static */ void
nsAppShell::OnMUISignalsInvalidated()
{
  if (sInstance) {
    sInstance->mMuiSignals = 0;
  }
}

bool
nsAppShell::DrainMUI(uint32_t aReceivedSignals)
{
  if (!mozilla::widget::MorphOSMUI::IsActive()) {
    mMuiSignals = 0;
    return false;
  }

  RefPtr<nsAppShell> self(this);
  const bool wasStale =
    (mMuiSignals == 0) || mozilla::widget::MorphOSMUI::AreSignalsStale();
  uint32_t sigs = wasStale ? 0 : aReceivedSignals;
  bool handled = mozilla::widget::MorphOSMUI::Pump(&sigs);
  mMuiSignals = sigs;

  // When MUI's signal mask was just refreshed (after window open/uniconify),
  // immediately drain any pending signals on the new mask (such as initial
  // window reveal / IDCMP_REFRESHWINDOW / active notifications).
  if (wasStale && mMuiSignals) {
    uint32_t ready = SetSignal(0, mMuiSignals) & mMuiSignals;
    if (ready) {
      uint32_t nextSigs = ready;
      if (mozilla::widget::MorphOSMUI::Pump(&nextSigs)) {
        handled = true;
      }
      mMuiSignals = nextSigs;
    }
  }

  nsTArray<mozilla::widget::MorphOSMUIRexxCommand> rexxCmds;
  mozilla::widget::MorphOSMUI::TakePendingRexxCommands(rexxCmds);
  for (size_t i = 0; i < rexxCmds.Length(); ++i) {
    handled = true;
    if (rexxCmds[i].kind == mozilla::widget::MorphOSMUIRexxCommand::Kind::OpenURL) {
      HandleRemoteOpenURL(rexxCmds[i].url, rexxCmds[i].newWindow);
    } else {
      HandleRemoteShow();
    }
  }

  // ARexx commands like SHOW / OPENURL can uniconify or open MUI windows,
  // changing MUI's signal mask and queuing Iconified=FALSE / ShowNotify.
  // Re-pump immediately so mMuiSignals and Gecko state stay in sync before
  // PaintDirtyWindows() and Wait().
  if (!rexxCmds.IsEmpty() || mozilla::widget::MorphOSMUI::AreSignalsStale()) {
    uint32_t refreshSigs = 0;
    if (mozilla::widget::MorphOSMUI::Pump(&refreshSigs)) {
      handled = true;
    }
    mMuiSignals = refreshSigs;
    if (mMuiSignals) {
      uint32_t ready = SetSignal(0, mMuiSignals) & mMuiSignals;
      if (ready) {
        uint32_t nextSigs = ready;
        if (mozilla::widget::MorphOSMUI::Pump(&nextSigs)) {
          handled = true;
        }
        mMuiSignals = nextSigs;
      }
    }
  }

  return handled;
}

bool
nsAppShell::DrainWakePort()
{
  if (!mWakePort) {
    return false;
  }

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
  if (!mIDCMPPort) {
    return false;
  }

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
    const ULONG type = notify->snm_Type;
    const APTR value = notify->snm_Value;

    if ((type == SCREENNOTIFY_TYPE_WORKBENCH && !value) ||
        type == SCREENNOTIFY_TYPE_CLOSESCREEN) {
      // Release blanker lock, visitor windows, overlays, and VRAM surfaces
      // before replying so Ambient/CloseWorkBench can close the screen.
      WakeLockListenerMorphOS::SuspendForScreenClose();
      nsWindow::SuspendAllForScreenClose();
      opened = false;
      ReplyMsg(message);
    } else {
      // SCREENNOTIFY_TYPE_PRIVATESCREEN carries a non-NULL screen name and
      // is not a reopen event; only WORKBENCH (non-NULL) and PUBLICSCREEN
      // indicate a public/Workbench screen opened.
      if (value && (type == SCREENNOTIFY_TYPE_PUBLICSCREEN ||
                    type == SCREENNOTIFY_TYPE_WORKBENCH)) {
        opened = true;
      }
      ReplyMsg(message);
    }
    handled = true;
  }

  if (opened) {
    nsScreenManagerMorphOS::RefreshScreens();
    nsWindow::ResumeAllAfterScreenOpen();
    WakeLockListenerMorphOS::ResumeAfterScreenOpen();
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

static void
BringDOMWindowToFront(mozIDOMWindowProxy* aWin)
{
  if (!aWin) {
    return;
  }
  nsCOMPtr<nsIWebNavigation> webNav(do_GetInterface(aWin));
  nsCOMPtr<nsIDocShellTreeItem> treeItem(do_QueryInterface(webNav));
  if (!treeItem) {
    return;
  }
  nsCOMPtr<nsIDocShellTreeItem> rootItem;
  treeItem->GetRootTreeItem(getter_AddRefs(rootItem));
  nsCOMPtr<nsIDocShellTreeOwner> treeOwner;
  if (rootItem) {
    rootItem->GetTreeOwner(getter_AddRefs(treeOwner));
  }
  nsCOMPtr<nsIBaseWindow> baseWin(do_QueryInterface(treeOwner));
  if (!baseWin) {
    return;
  }
  nsCOMPtr<nsIWidget> widget;
  baseWin->GetMainWidget(getter_AddRefs(widget));
  if (!widget) {
    return;
  }
  if (mozilla::widget::MorphOSMUI::IsIconified()) {
    mozilla::widget::MorphOSMUI::SetIconified(false);
  }
  widget->Show(true);
  struct Window* nativeWin =
    static_cast<struct Window*>(widget->GetNativeData(NS_NATIVE_WINDOW));
  if (nativeWin) {
    if (nativeWin->WScreen) {
      ScreenToFront(nativeWin->WScreen);
    }
    WindowToFront(nativeWin);
  }
  widget->SetFocus(true);
}

static bool
GetBrowserDOMWindowFromProxy(mozIDOMWindowProxy* aWin,
                             nsIBrowserDOMWindow** aOut)
{
  *aOut = nullptr;
  if (!aWin) {
    return false;
  }
  nsCOMPtr<nsIWebNavigation> webNav(do_GetInterface(aWin));
  nsCOMPtr<nsIDocShellTreeItem> treeItem(do_QueryInterface(webNav));
  if (!treeItem) {
    return false;
  }
  nsCOMPtr<nsIDocShellTreeItem> rootItem;
  treeItem->GetRootTreeItem(getter_AddRefs(rootItem));
  nsCOMPtr<nsPIDOMWindowOuter> rootWin =
    rootItem ? rootItem->GetWindow() : nullptr;
  nsCOMPtr<nsIDOMChromeWindow> chromeWin(do_QueryInterface(rootWin));
  if (!chromeWin) {
    return false;
  }
  chromeWin->GetBrowserDOMWindow(aOut);
  return *aOut != nullptr;
}

static bool
HasExplicitURIScheme(const nsACString& aStr)
{
  nsAutoCString s(aStr);
  if (s.Find("://") >= 0) {
    return true;
  }
  return StringBeginsWith(s, NS_LITERAL_CSTRING("about:"),
                          nsCaseInsensitiveCStringComparator()) ||
         StringBeginsWith(s, NS_LITERAL_CSTRING("data:"),
                          nsCaseInsensitiveCStringComparator()) ||
         StringBeginsWith(s, NS_LITERAL_CSTRING("chrome:"),
                          nsCaseInsensitiveCStringComparator()) ||
         StringBeginsWith(s, NS_LITERAL_CSTRING("javascript:"),
                          nsCaseInsensitiveCStringComparator()) ||
         StringBeginsWith(s, NS_LITERAL_CSTRING("mailto:"),
                          nsCaseInsensitiveCStringComparator()) ||
         StringBeginsWith(s, NS_LITERAL_CSTRING("view-source:"),
                          nsCaseInsensitiveCStringComparator());
}

static nsresult
ResolveRemoteURI(const nsACString& aInput, nsIURI** aOutURI)
{
  *aOutURI = nullptr;
  nsAutoCString spec(aInput);
  spec.Trim(" \t\r\n");
  if (spec.IsEmpty()) {
    return NS_ERROR_INVALID_ARG;
  }

  if (!HasExplicitURIScheme(spec)) {
    char resolved[1024];
    if (MorphOSResolveExistingPath(spec.get(), resolved, sizeof(resolved))) {
      nsCOMPtr<nsIFile> file;
      if (NS_SUCCEEDED(NS_NewNativeLocalFile(nsDependentCString(resolved),
                                             false, getter_AddRefs(file))) &&
          file &&
          NS_SUCCEEDED(NS_NewFileURI(aOutURI, file)) && *aOutURI) {
        return NS_OK;
      }
    }
  }

  if (NS_SUCCEEDED(NS_NewURI(aOutURI, spec)) && *aOutURI) {
    return NS_OK;
  }

  nsCOMPtr<nsIURIFixup> fixup(do_GetService(NS_URIFIXUP_CONTRACTID));
  if (fixup) {
    return fixup->CreateFixupURI(spec, nsIURIFixup::FIXUP_FLAG_NONE,
                                 nullptr, aOutURI);
  }
  return NS_ERROR_FAILURE;
}

static bool
PrepareRemoteOpen(const nsACString& aURL,
                  nsIURI** aURI,
                  nsIWindowMediator** aWM,
                  mozIDOMWindowProxy** aNavWin,
                  nsIBrowserDOMWindow** aBWin)
{
  *aURI = nullptr;
  *aWM = nullptr;
  *aNavWin = nullptr;
  *aBWin = nullptr;

  nsCOMPtr<nsIURI> uri;
  if (NS_FAILED(ResolveRemoteURI(aURL, getter_AddRefs(uri))) || !uri) {
    return false;
  }

  nsCOMPtr<nsIWindowMediator> wm(do_GetService(NS_WINDOWMEDIATOR_CONTRACTID));
  if (!wm) {
    return false;
  }

  nsCOMPtr<mozIDOMWindowProxy> navWin;
  wm->GetMostRecentWindow(u"navigator:browser", getter_AddRefs(navWin));
  if (!navWin) {
    return false;
  }

  nsCOMPtr<nsIBrowserDOMWindow> bwin;
  if (!GetBrowserDOMWindowFromProxy(navWin, getter_AddRefs(bwin)) || !bwin) {
    return false;
  }

  uri.forget(aURI);
  wm.forget(aWM);
  navWin.forget(aNavWin);
  bwin.forget(aBWin);
  return true;
}

static bool
FinishRemoteOpen(nsIURI* aURI,
                 nsIWindowMediator* aWM,
                 mozIDOMWindowProxy* aNavWin,
                 nsIBrowserDOMWindow* aBWin,
                 bool aNewWindow)
{
  int16_t where = aNewWindow ? nsIBrowserDOMWindow::OPEN_NEWWINDOW
                             : nsIBrowserDOMWindow::OPEN_NEWTAB;
  nsCOMPtr<mozIDOMWindowProxy> opened;
  nsresult rv = aBWin->OpenURI(aURI, nullptr, where,
                               nsIBrowserDOMWindow::OPEN_EXTERNAL,
                               getter_AddRefs(opened));
  if (NS_FAILED(rv)) {
    return false;
  }

  if (aNewWindow) {
    nsCOMPtr<mozIDOMWindowProxy> topWin;
    aWM->GetMostRecentWindow(u"navigator:browser", getter_AddRefs(topWin));
    BringDOMWindowToFront(topWin ? topWin.get() : aNavWin);
  } else {
    BringDOMWindowToFront(aNavWin);
  }
  return true;
}

bool
nsAppShell::HandleRemoteOpenURL(const nsACString& aURL, bool aNewWindow)
{
  nsCOMPtr<nsIURI> uri;
  nsCOMPtr<nsIWindowMediator> wm;
  nsCOMPtr<mozIDOMWindowProxy> navWin;
  nsCOMPtr<nsIBrowserDOMWindow> bwin;
  if (!PrepareRemoteOpen(aURL, getter_AddRefs(uri), getter_AddRefs(wm),
                         getter_AddRefs(navWin), getter_AddRefs(bwin))) {
    return false;
  }
  return FinishRemoteOpen(uri, wm, navWin, bwin, aNewWindow);
}

void
nsAppShell::HandleRemoteShow()
{
  if (mozilla::widget::MorphOSMUI::IsIconified()) {
    mozilla::widget::MorphOSMUI::SetIconified(false);
  }
  nsCOMPtr<nsIWindowMediator> wm(do_GetService(NS_WINDOWMEDIATOR_CONTRACTID));
  if (!wm) {
    return;
  }
  nsCOMPtr<mozIDOMWindowProxy> navWin;
  wm->GetMostRecentWindow(u"navigator:browser", getter_AddRefs(navWin));
  if (!navWin) {
    wm->GetMostRecentWindow(nullptr, getter_AddRefs(navWin));
  }
  BringDOMWindowToFront(navWin);
}

void
nsAppShell::HandleRemoteQuit()
{
  nsCOMPtr<nsIAppStartup> appStartup(do_GetService(NS_APPSTARTUP_CONTRACTID));
  if (appStartup) {
    appStartup->Quit(nsIAppStartup::eAttemptQuit);
  }
}

void
nsAppShell::HandleBreakQuit()
{
  if (mBreakQuitRequested) {
    return;
  }
  mBreakQuitRequested = true;
  HandleRemoteQuit();
  bool shuttingDown = false;
  nsCOMPtr<nsIAppStartup> appStartup(do_GetService(NS_APPSTARTUP_CONTRACTID));
  if (!appStartup || NS_FAILED(appStartup->GetShuttingDown(&shuttingDown)) ||
      !shuttingDown) {
    mBreakQuitRequested = false;
  }
}

bool
nsAppShell::DrainRemotePort()
{
  if (!mRemotePort) {
    return false;
  }

  RefPtr<nsAppShell> self(this);
  bool handled = false;
  struct Message* message;
  while (mRemotePort && (message = GetMsg(mRemotePort))) {
    bool valid = false;
    uint32_t flags = 0;
    nsAutoCString url;

    if (message->mn_Length >= sizeof(struct MorphOSRemoteMsg)) {
      struct MorphOSRemoteMsg* rmsg =
        reinterpret_cast<struct MorphOSRemoteMsg*>(message);
      if (rmsg->magic == MORPHOS_REMOTE_MAGIC) {
        valid = true;
        rmsg->accepted = 1;
        flags = rmsg->flags;
        size_t len = strnlen(rmsg->url, sizeof(rmsg->url) - 1);
        url.Assign(rmsg->url, len);
      }
    }

    // Reply before running Gecko actions that may spin nested event loops
    // or initiate shutdown.
    ReplyMsg(message);
    handled = true;

    if (!valid) {
      continue;
    }

    if (flags & MORPHOS_REMOTE_FLAG_QUIT) {
      HandleRemoteQuit();
    } else if (!url.IsEmpty()) {
      bool newWindow = (flags & MORPHOS_REMOTE_FLAG_NEWWINDOW) != 0;
      HandleRemoteOpenURL(url, newWindow);
    } else if (flags & MORPHOS_REMOTE_FLAG_SHOW) {
      HandleRemoteShow();
    }
  }

  return handled;
}

static bool
NextARexxToken(const char*& aPtr, nsACString& aOut)
{
  aOut.Truncate();
  while (*aPtr == ' ' || *aPtr == '\t' || *aPtr == '\r' || *aPtr == '\n') {
    ++aPtr;
  }
  if (!*aPtr) {
    return false;
  }

  if (*aPtr == '"' || *aPtr == '\'') {
    char quote = *aPtr++;
    while (*aPtr && *aPtr != quote) {
      aOut.Append(*aPtr++);
    }
    if (*aPtr == quote) {
      ++aPtr;
    }
    return true;
  }

  while (*aPtr && *aPtr != ' ' && *aPtr != '\t' &&
         *aPtr != '\r' && *aPtr != '\n') {
    if ((*aPtr == '"' || *aPtr == '\'') && !aOut.IsEmpty() &&
        aOut.Last() == '=') {
      char quote = *aPtr++;
      while (*aPtr && *aPtr != quote) {
        aOut.Append(*aPtr++);
      }
      if (*aPtr == quote) {
        ++aPtr;
      }
      break;
    }
    aOut.Append(*aPtr++);
  }
  return true;
}

bool
nsAppShell::DrainARexxPort()
{
  if (!mARexxPort) {
    return false;
  }

  RefPtr<nsAppShell> self(this);
  bool handled = false;
  struct Message* message;
  while (mARexxPort && (message = GetMsg(mARexxPort))) {
    if (message->mn_Length < sizeof(struct RexxMsg)) {
      ReplyMsg(message);
      handled = true;
      continue;
    }

    struct RexxMsg* rmsg = reinterpret_cast<struct RexxMsg*>(message);
    rmsg->rm_Result1 = RC_OK;
    rmsg->rm_Result2 = 0;

    if ((rmsg->rm_Action & RXCODEMASK) != RXCOMM || !ARG0(rmsg)) {
      rmsg->rm_Result1 = RC_ERROR;
      ReplyMsg(message);
      handled = true;
      continue;
    }

    nsAutoCString cmdLine(reinterpret_cast<const char*>(ARG0(rmsg)));
    const char* ptr = cmdLine.get();
    nsAutoCString verb;
    if (!NextARexxToken(ptr, verb)) {
      rmsg->rm_Result1 = RC_ERROR;
      ReplyMsg(message);
      handled = true;
      continue;
    }

    if (verb.LowerCaseEqualsLiteral("quit")) {
      // Reply before Quit() unwinds the app shell.
      ReplyMsg(message);
      handled = true;
      HandleRemoteQuit();
      continue;
    }

    if (verb.LowerCaseEqualsLiteral("show") ||
        verb.LowerCaseEqualsLiteral("screentofront")) {
      ReplyMsg(message);
      handled = true;
      HandleRemoteShow();
      continue;
    }

    if (verb.LowerCaseEqualsLiteral("open") ||
        verb.LowerCaseEqualsLiteral("openurl") ||
        verb.LowerCaseEqualsLiteral("gotourl")) {
      nsAutoCString url;
      bool newWindow = false;
      nsAutoCString tok;
      while (NextARexxToken(ptr, tok)) {
        if (tok.LowerCaseEqualsLiteral("newwindow") ||
            tok.LowerCaseEqualsLiteral("newwin")) {
          newWindow = true;
        } else if (tok.LowerCaseEqualsLiteral("newtab")) {
          newWindow = false;
        } else if (tok.LowerCaseEqualsLiteral("url")) {
          continue;
        } else if (tok.Length() >= 4 && !strncasecmp(tok.get(), "url=", 4)) {
          url.Assign(tok.get() + 4, tok.Length() - 4);
        } else if (url.IsEmpty()) {
          url.Assign(tok);
        }
      }

      if (url.IsEmpty()) {
        ReplyMsg(message);
        handled = true;
        HandleRemoteShow();
      } else {
        nsCOMPtr<nsIURI> uri;
        nsCOMPtr<nsIWindowMediator> wm;
        nsCOMPtr<mozIDOMWindowProxy> navWin;
        nsCOMPtr<nsIBrowserDOMWindow> bwin;
        bool ready = PrepareRemoteOpen(url, getter_AddRefs(uri),
                                       getter_AddRefs(wm),
                                       getter_AddRefs(navWin),
                                       getter_AddRefs(bwin));
        rmsg->rm_Result1 = ready ? RC_OK : RC_ERROR;
        // Reply before OpenURI so nested modal loops or shutdown unwinds
        // cannot stall or leak the caller's RexxMsg.
        ReplyMsg(message);
        handled = true;
        if (ready) {
          FinishRemoteOpen(uri, wm, navWin, bwin, newWindow);
        }
      }
      continue;
    }

    rmsg->rm_Result1 = RC_ERROR;
    ReplyMsg(message);
    handled = true;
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
