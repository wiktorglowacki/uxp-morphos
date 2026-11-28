/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef WakeLockListenerMorphOS_h__
#define WakeLockListenerMorphOS_h__

#include "nsIDOMWakeLockListener.h"

struct Screen;

class WakeLockListenerMorphOS final : public nsIDOMMozWakeLockListener
{
public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIDOMMOZWAKELOCKLISTENER

  static void Init();
  static void Shutdown();
  static void SuspendForScreenClose();
  static void ResumeAfterScreenOpen();

private:
  WakeLockListenerMorphOS();
  ~WakeLockListenerMorphOS();

  void InhibitBlanker();
  void ReleaseBlanker();

  struct Screen* mInhibitedScreen;
  bool mBlankerInhibited;
  bool mActive;
  bool mScreenClosed;
};

#endif /* WakeLockListenerMorphOS_h__ */
