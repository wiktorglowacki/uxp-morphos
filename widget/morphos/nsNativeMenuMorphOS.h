/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef nsNativeMenuMorphOS_h__
#define nsNativeMenuMorphOS_h__

#include "nsCOMPtr.h"
#include "nsINativeMenuService.h"
#include "nsStubMutationObserver.h"
#include "nsTArray.h"

class nsIContent;
class nsWindow;

class nsNativeMenuBarMorphOS final : public nsStubMutationObserver
{
public:
  nsNativeMenuBarMorphOS(nsWindow* aWindow, nsIContent* aMenuBarNode);

  NS_DECL_ISUPPORTS
  NS_DECL_NSIMUTATIONOBSERVER_ATTRIBUTECHANGED
  NS_DECL_NSIMUTATIONOBSERVER_CONTENTAPPENDED
  NS_DECL_NSIMUTATIONOBSERVER_CONTENTINSERTED
  NS_DECL_NSIMUTATIONOBSERVER_CONTENTREMOVED
  NS_DECL_NSIMUTATIONOBSERVER_NODEWILLBEDESTROYED

  nsresult Init();
  void Destroy();
  void DetachForExit();
  bool IsDestroyed() const { return mDestroyed; }
  nsIContent* GetMenuBarNode() const { return mMenuBarNode; }

  void ScheduleRebuild();
  void RebuildNow();
  void RunLazyPopulate();
  void UpdateShellShowingMenuBar();

private:
  ~nsNativeMenuBarMorphOS();

  void RemoveObservers();

  nsWindow* mWindow;
  nsCOMPtr<nsIContent> mMenuBarNode;
  nsTArray<nsCOMPtr<nsIContent>> mObservedNodes;
  bool mDestroyed;
  bool mRebuildScheduled;
  bool mInRebuild;
  bool mInLazyPopulate;
  bool mLazyPopulateDone;
};

class nsNativeMenuServiceMorphOS final : public nsINativeMenuService
{
public:
  nsNativeMenuServiceMorphOS() = default;

  NS_DECL_ISUPPORTS
  NS_IMETHOD CreateNativeMenuBar(nsIWidget* aParent,
                                 nsIContent* aMenuBarNode) override;

  static void Shutdown();

private:
  ~nsNativeMenuServiceMorphOS() = default;
};

#endif /* nsNativeMenuMorphOS_h__ */
