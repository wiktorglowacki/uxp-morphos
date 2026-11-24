/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"
#include "mozilla/dom/CompositionEvent.h"
#include "mozilla/dom/ScrollAreaEvent.h"
#include "mozilla/TextEvents.h"
#include "nsCycleCollectionTraversalCallback.h"
#include "nsGlobalWindow.h"

using namespace mozilla;
using namespace mozilla::dom;

namespace {

class ChildCallback final : public nsCycleCollectionTraversalCallback
{
public:
  explicit ChildCallback(nsISupports* aExpected)
    : mExpected(aExpected), mSeen(false)
  {
    mFlags = WANT_ALL_TRACES;
  }

  NS_IMETHOD_(void) DescribeRefCountedNode(nsrefcnt, const char*) override {}
  NS_IMETHOD_(void) DescribeGCedNode(bool, const char*, uint64_t) override {}
  NS_IMETHOD_(void) NoteXPCOMChild(nsISupports* aChild) override
  {
    mSeen |= aChild == mExpected;
  }
  NS_IMETHOD_(void) NoteJSChild(const JS::GCCellPtr&) override {}
  NS_IMETHOD_(void) NoteNativeChild(void*, nsCycleCollectionParticipant*) override {}
  NS_IMETHOD_(void) NoteNextEdgeName(const char*) override {}

  nsISupports* mExpected;
  bool mSeen;
};

class CompositionWithRange final : public CompositionEvent
{
public:
  explicit CompositionWithRange(nsPIDOMWindowInner* aOwner)
    : CompositionEvent(nullptr, nullptr, nullptr)
  {
    TextRange range;
    mRanges.AppendElement(new TextClause(aOwner, range, nullptr));
  }
  TextClause* Range() { return mRanges[0]; }
  bool HasRanges() { return !mRanges.IsEmpty(); }
};

class ScrollWithRect final : public ScrollAreaEvent
{
public:
  ScrollWithRect() : ScrollAreaEvent(nullptr, nullptr, nullptr) {}
  DOMRect* Rect() { return mClientArea; }
};

template<class T>
void CheckOwnedChild(T* aEvent, nsISupports* aChild)
{
  nsXPCOMCycleCollectionParticipant* participant = nullptr;
  ASSERT_EQ(NS_OK, aEvent->QueryInterface(
    NS_GET_IID(nsXPCOMCycleCollectionParticipant),
    reinterpret_cast<void**>(&participant)));
  nsISupports* object = nullptr;
  ASSERT_EQ(NS_OK, aEvent->QueryInterface(
    NS_GET_IID(nsCycleCollectionISupports), reinterpret_cast<void**>(&object)));
  ASSERT_TRUE(participant);
  ASSERT_TRUE(object);
  ChildCallback callback(aChild);
  ASSERT_EQ(NS_OK, participant->Traverse(object, callback));
  EXPECT_TRUE(callback.mSeen);
  participant->Unlink(object);
}

TEST(EventCycleCollection, CompositionRanges)
{
  RefPtr<nsGlobalWindow> outer = nsGlobalWindow::Create(nullptr);
  RefPtr<nsGlobalWindow> inner = nsGlobalWindow::Create(outer);
  RefPtr<CompositionWithRange> event = new CompositionWithRange(inner->AsInner());
  CheckOwnedChild(event.get(), event->Range());
  EXPECT_FALSE(event->HasRanges());
}

TEST(EventCycleCollection, ScrollClientArea)
{
  RefPtr<ScrollWithRect> event = new ScrollWithRect();
  CheckOwnedChild(event.get(), static_cast<DOMRectReadOnly*>(event->Rect()));
  EXPECT_EQ(nullptr, event->Rect());
}

} // namespace
