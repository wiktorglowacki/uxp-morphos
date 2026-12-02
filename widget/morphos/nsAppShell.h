/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsAppShell_h__
#define nsAppShell_h__

#include "mozilla/Atomics.h"
#include "nsBaseAppShell.h"
#include "nsStringFwd.h"

struct Library;
struct Message;
struct MsgPort;

/**
 * The MorphOS event loop.  Two message ports: the IDCMP port shared by every
 * nsWindow (WA_UserPort) and a wake port used by ScheduleNativeEventCallback
 * from any thread and by paint requests from nsWindow::Invalidate.
 *
 * libnix has no pipe() (MORPHOS-LIBNIX-GAP-SWEEP.md), so the wake-up is a
 * message put onto the wake port rather than gtk's pipe byte; the loop waits
 * on both ports' signal bits.
 */
class nsAppShell final : public nsBaseAppShell
{
public:
  nsAppShell();

  nsresult Init();

  // nsBaseAppShell overrides:
  NS_IMETHOD Exit(void) override;
  virtual void ScheduleNativeEventCallback() override;
  virtual bool ProcessNextNativeEvent(bool mayWait) override;

  static nsAppShell* GetInstance() { return sInstance; }

  struct MsgPort* GetMsgPort() const { return mIDCMPPort; }
  struct MsgPort* GetWorkbenchPort() const { return mWorkbenchPort; }

  /**
   * Ask the loop to run one paint pass (main thread only): nsWindow passes
   * the request on to the wake port.
   */
  void SchedulePaint();

private:
  virtual ~nsAppShell();

  void ClosePublicPorts();
  void ReleaseResources();
  static void ReleaseResourcesAtExit();
  bool DrainWakePort();
  bool DrainMUI(uint32_t aReceivedSignals);
  bool DrainIDCMPPort();
  bool DrainScreenNotifyPort();
  bool DrainWorkbenchPort();
  bool DrainRemotePort();
  bool DrainARexxPort();
  static void OnMUIQuit();
  static void OnMUIIconifiedChanged(bool aIconified);
  static void OnMUISignalsInvalidated();
  bool HandleRemoteOpenURL(const nsACString& aURL, bool aNewWindow);
  void HandleRemoteShow();
  void HandleRemoteQuit();
  void HandleBreakQuit();
  void TraceRates();

  static nsAppShell* sInstance;

  struct MsgPort* mIDCMPPort;
  struct MsgPort* mWakePort;
  struct MsgPort* mWorkbenchPort;
  struct MsgPort* mRemotePort;
  struct MsgPort* mARexxPort;
  char mRemotePortName[32];
  char mARexxPortName[32];
  uint32_t mSignalMask;
  uint32_t mMuiSignals;

  // screennotify.library clients: public-screen close/open events (a Screen
  // Prefs mode change closes and reopens the Workbench screen) arrive here
  // and refresh the cached nsScreenMorphOS attributes.
  struct Library* mScreenNotifyBase;
  struct MsgPort* mScreenNotifyPort;
  void* mPubScreenClient;
  void* mWorkbenchClient;

  /**
   * One wake message in flight at most.  The flag is set before the PutMsg()
   * and cleared by the drain, so any number of threads may ask for a wake-up
   * for the price of a single message (the base class coalesces the rest).
   */
  mozilla::Atomic<bool> mWakePending;

  // Paint requests are main-thread only, so plain flags are enough.
  mozilla::Atomic<bool> mPaintPending;
  mozilla::Atomic<bool> mPaintRequested;
  bool mBreakQuitRequested;

  // Once-a-second rate trace (see TraceRates()).
  mozilla::Atomic<uint32_t> mWakeCount;
  uint32_t mPaintCount;
  uint32_t mIdcmpCount;
  uint32_t mWakeCountAtTrace;
  uint32_t mPaintCountAtTrace;
  PRIntervalTime mTraceWindowStart;
};

#endif /* nsAppShell_h__ */
