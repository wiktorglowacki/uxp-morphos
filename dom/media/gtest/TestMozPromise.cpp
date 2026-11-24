/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"

#include "mozilla/TaskQueue.h"
#include "mozilla/MozPromise.h"

#include "nsISupportsImpl.h"
#include "mozilla/SharedThreadPool.h"
#include "VideoUtils.h"
#include "MediaData.h"

using namespace mozilla;

typedef MozPromise<int, double, false> TestPromise;
typedef TestPromise::ResolveOrRejectValue RRValue;

class MOZ_STACK_CLASS AutoTaskQueue
{
public:
  AutoTaskQueue()
    : mTaskQueue(new TaskQueue(GetMediaThreadPool(MediaThreadType::PLAYBACK)))
  {}

  ~AutoTaskQueue()
  {
    mTaskQueue->AwaitShutdownAndIdle();
  }

  TaskQueue* Queue() { return mTaskQueue; }
private:
  RefPtr<TaskQueue> mTaskQueue;
};

class DelayedResolveOrReject : public Runnable
{
public:
  DelayedResolveOrReject(TaskQueue* aTaskQueue,
                         TestPromise::Private* aPromise,
                         TestPromise::ResolveOrRejectValue aValue,
                         int aIterations)
  : mTaskQueue(aTaskQueue)
  , mPromise(aPromise)
  , mValue(aValue)
  , mIterations(aIterations)
  {}

  NS_IMETHOD Run() override
  {
    MOZ_ASSERT(mTaskQueue->IsCurrentThreadIn());
    if (!mPromise) {
      // Canceled.
      return NS_OK;
    }

    if (--mIterations == 0) {
      mPromise->ResolveOrReject(mValue, __func__);
    } else {
      nsCOMPtr<nsIRunnable> r = this;
      mTaskQueue->Dispatch(r.forget());
    }

    return NS_OK;
  }

  void Cancel() {
    mPromise = nullptr;
  }

protected:
  ~DelayedResolveOrReject() {}

private:
  RefPtr<TaskQueue> mTaskQueue;
  RefPtr<TestPromise::Private> mPromise;
  TestPromise::ResolveOrRejectValue mValue;
  int mIterations;
};

template<typename FunctionType>
void
RunOnTaskQueue(TaskQueue* aQueue, FunctionType aFun)
{
  nsCOMPtr<nsIRunnable> r = NS_NewRunnableFunction(aFun);
  aQueue->Dispatch(r.forget());
}

// std::function can't come soon enough. :-(
#define DO_FAIL []()->void { EXPECT_TRUE(false); }

TEST(MozPromise, BasicResolve)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue] () -> void {
    TestPromise::CreateAndResolve(42, __func__)->Then(queue, __func__,
      [queue] (int aResolveValue) -> void { EXPECT_EQ(aResolveValue, 42); queue->BeginShutdown(); },
      DO_FAIL);
  });
}

TEST(MozPromise, BasicReject)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue] () -> void {
    TestPromise::CreateAndReject(42.0, __func__)->Then(queue, __func__,
      DO_FAIL,
      [queue] (int aRejectValue) -> void { EXPECT_EQ(aRejectValue, 42.0); queue->BeginShutdown(); });
  });
}

TEST(MozPromise, BasicResolveOrRejectResolved)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue] () -> void {
    TestPromise::CreateAndResolve(42, __func__)->Then(queue, __func__,
      [queue] (const TestPromise::ResolveOrRejectValue& aValue) -> void
      {
        EXPECT_TRUE(aValue.IsResolve());
        EXPECT_FALSE(aValue.IsReject());
        EXPECT_FALSE(aValue.IsNothing());
        EXPECT_EQ(aValue.ResolveValue(), 42);
        queue->BeginShutdown();
      });
  });
}

TEST(MozPromise, BasicResolveOrRejectRejected)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue] () -> void {
    TestPromise::CreateAndReject(42.0, __func__)->Then(queue, __func__,
      [queue] (const TestPromise::ResolveOrRejectValue& aValue) -> void
      {
        EXPECT_TRUE(aValue.IsReject());
        EXPECT_FALSE(aValue.IsResolve());
        EXPECT_FALSE(aValue.IsNothing());
        EXPECT_EQ(aValue.RejectValue(), 42.0);
        queue->BeginShutdown();
      });
  });
}

TEST(MozPromise, AsyncResolve)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue] () -> void {
    RefPtr<TestPromise::Private> p = new TestPromise::Private(__func__);

    // Kick off three racing tasks, and make sure we get the one that finishes earliest.
    RefPtr<DelayedResolveOrReject> a = new DelayedResolveOrReject(queue, p, RRValue::MakeResolve(32), 10);
    RefPtr<DelayedResolveOrReject> b = new DelayedResolveOrReject(queue, p, RRValue::MakeResolve(42), 5);
    RefPtr<DelayedResolveOrReject> c = new DelayedResolveOrReject(queue, p, RRValue::MakeReject(32.0), 7);

    nsCOMPtr<nsIRunnable> ref = a.get();
    queue->Dispatch(ref.forget());
    ref = b.get();
    queue->Dispatch(ref.forget());
    ref = c.get();
    queue->Dispatch(ref.forget());

    p->Then(queue, __func__, [queue, a, b, c] (int aResolveValue) -> void {
      EXPECT_EQ(aResolveValue, 42);
      a->Cancel();
      b->Cancel();
      c->Cancel();
      queue->BeginShutdown();
    }, DO_FAIL);
  });
}

TEST(MozPromise, CompletionPromises)
{
  bool invokedPass = false;
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue, &invokedPass] () -> void {
    TestPromise::CreateAndResolve(40, __func__)
    ->Then(queue, __func__,
      [] (int aVal) -> RefPtr<TestPromise> { return TestPromise::CreateAndResolve(aVal + 10, __func__); },
      DO_FAIL)
    ->CompletionPromise()
    ->Then(queue, __func__, [&invokedPass] () -> void { invokedPass = true; }, DO_FAIL)
    ->CompletionPromise()
    ->Then(queue, __func__,
      [queue] (int aVal) -> RefPtr<TestPromise> {
        RefPtr<TestPromise::Private> p = new TestPromise::Private(__func__);
        nsCOMPtr<nsIRunnable> resolver = new DelayedResolveOrReject(queue, p, RRValue::MakeResolve(aVal - 8), 10);
        queue->Dispatch(resolver.forget());
        return RefPtr<TestPromise>(p);
      },
      DO_FAIL)
    ->CompletionPromise()
    ->Then(queue, __func__,
      [queue] (int aVal) -> RefPtr<TestPromise> { return TestPromise::CreateAndReject(double(aVal - 42) + 42.0, __func__); },
      DO_FAIL)
    ->CompletionPromise()
    ->Then(queue, __func__,
      DO_FAIL,
      [queue, &invokedPass] (double aVal) -> void { EXPECT_EQ(aVal, 42.0); EXPECT_TRUE(invokedPass); queue->BeginShutdown(); });
  });
}

TEST(MozPromise, PromiseAllResolve)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue] () -> void {

    nsTArray<RefPtr<TestPromise>> promises;
    promises.AppendElement(TestPromise::CreateAndResolve(22, __func__));
    promises.AppendElement(TestPromise::CreateAndResolve(32, __func__));
    promises.AppendElement(TestPromise::CreateAndResolve(42, __func__));

    TestPromise::All(queue, promises)->Then(queue, __func__,
      [queue] (const nsTArray<int>& aResolveValues) -> void {
        EXPECT_EQ(aResolveValues.Length(), 3UL);
        EXPECT_EQ(aResolveValues[0], 22);
        EXPECT_EQ(aResolveValues[1], 32);
        EXPECT_EQ(aResolveValues[2], 42);
        queue->BeginShutdown();
      },
      DO_FAIL
    );
  });
}

TEST(MozPromise, PromiseAllReject)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue] () -> void {

    nsTArray<RefPtr<TestPromise>> promises;
    promises.AppendElement(TestPromise::CreateAndResolve(22, __func__));
    promises.AppendElement(TestPromise::CreateAndReject(32.0, __func__));
    promises.AppendElement(TestPromise::CreateAndResolve(42, __func__));
   // Ensure that more than one rejection doesn't cause a crash (bug #1207312)
    promises.AppendElement(TestPromise::CreateAndReject(52.0, __func__));

    TestPromise::All(queue, promises)->Then(queue, __func__,
      DO_FAIL,
      [queue] (float aRejectValue) -> void {
        EXPECT_EQ(aRejectValue, 32.0);
        queue->BeginShutdown();
      }
    );
  });
}

// Test we don't hit the assertions in MozPromise when exercising promise
// chaining upon task queue shutdown.
TEST(MozPromise, Chaining)
{
  MozPromiseRequestHolder<TestPromise> holder;
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();

  RunOnTaskQueue(queue, [queue, &holder] () {
    auto p = TestPromise::CreateAndResolve(42, __func__);
    const size_t kIterations = 100;
    for (size_t i = 0; i < kIterations; ++i) {
      p = p->Then(queue, __func__,
        [] (int aVal) {
          EXPECT_EQ(aVal, 42);
        },
        [] () {}
      )->CompletionPromise();

      if (i == kIterations / 2) {
        p->Then(queue, __func__,
          [queue, &holder] () {
            holder.Disconnect();
            queue->BeginShutdown();
          },
          DO_FAIL);
      }
    }
    // We will hit the assertion if we don't disconnect the leaf Request
    // in the promise chain.
    holder.Begin(p->Then(queue, __func__, [] () {}, [] () {}));
  });
}


// InvokeAsync must own a refcounted raw argument until its queued call runs.
// Decoder callers drop their MediaRawData reference immediately after Decode.
class InvokeAsyncSample final : public MediaRawData
{
public:
  explicit InvokeAsyncSample(bool* aDestroyed) : mDestroyed(aDestroyed)
  {
    mTime = 42;
  }
private:
  ~InvokeAsyncSample() override { *mDestroyed = true; }
  bool* mDestroyed;
};

class InvokeAsyncTarget final
{
public:
  NS_INLINE_DECL_THREADSAFE_REFCOUNTING(InvokeAsyncTarget)
  RefPtr<TestPromise> ReadSample(MediaRawData* aSample)
  {
    return TestPromise::CreateAndResolve(aSample->mTime, __func__);
  }
  RefPtr<TestPromise> TakeValue(UniquePtr<int> aValue)
  {
    return TestPromise::CreateAndResolve(*aValue, __func__);
  }
private:
  ~InvokeAsyncTarget() {}
};

TEST(MozPromise, InvokeAsyncRetainsRawSample)
{
  bool destroyed = false;
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue, &destroyed] {
    RefPtr<InvokeAsyncTarget> target = new InvokeAsyncTarget;
    RefPtr<MediaRawData> sample = new InvokeAsyncSample(&destroyed);
    auto p = InvokeAsync<MediaRawData*>(queue, target.get(), __func__,
                                       &InvokeAsyncTarget::ReadSample, sample.get());
    sample = nullptr;
    EXPECT_FALSE(destroyed);
    p->Then(queue, __func__,
      [queue, &destroyed](int aValue) {
        EXPECT_EQ(aValue, 42);
        EXPECT_TRUE(destroyed);
        queue->BeginShutdown();
      },
      [queue]() { ADD_FAILURE(); queue->BeginShutdown(); });
  });
}

TEST(MozPromise, InvokeAsyncMoveOnlyArgument)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RefPtr<InvokeAsyncTarget> target = new InvokeAsyncTarget;
  UniquePtr<int> value(new int(42));
  InvokeAsync(queue, target.get(), __func__,
              &InvokeAsyncTarget::TakeValue, Move(value))
    ->Then(queue, __func__,
      [queue](int aValue) {
        EXPECT_EQ(aValue, 42);
        queue->BeginShutdown();
      },
      [queue]() { ADD_FAILURE(); queue->BeginShutdown(); });
  EXPECT_FALSE(value);
}

TEST(MozPromise, InvokeAsyncLambdaRejectsAndReleasesCapture)
{
  bool destroyed = false;
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue, &destroyed] {
    RefPtr<MediaRawData> sample = new InvokeAsyncSample(&destroyed);
    auto p = InvokeAsync(queue, __func__, [sample]() -> RefPtr<TestPromise> {
      EXPECT_EQ(sample->mTime, 42);
      return TestPromise::CreateAndReject(42.0, __func__);
    });
    sample = nullptr;
    EXPECT_FALSE(destroyed);
    p->Then(queue, __func__,
      [queue]() { ADD_FAILURE(); queue->BeginShutdown(); },
      [queue, &destroyed](double aError) {
        EXPECT_EQ(aError, 42.0);
        EXPECT_TRUE(destroyed);
        queue->BeginShutdown();
      });
  });
}


TEST(MozPromise, DirectChainingBetweenQueues)
{
  AutoTaskQueue first;
  AutoTaskQueue second;
  RefPtr<TaskQueue> a = first.Queue();
  RefPtr<TaskQueue> b = second.Queue();
  TestPromise::CreateAndResolve(21, __func__)
    ->Then(a, __func__,
      [](int aValue) -> RefPtr<TestPromise> {
        return TestPromise::CreateAndResolve(aValue * 2, __func__);
      },
      DO_FAIL)
    ->Then(b, __func__,
      [](int aValue) -> RefPtr<TestPromise> {
        return TestPromise::CreateAndReject(aValue, __func__);
      },
      DO_FAIL)
    ->Then(a, __func__, DO_FAIL,
      [a, b](double aError) {
        EXPECT_EQ(aError, 42.0);
        a->BeginShutdown();
        b->BeginShutdown();
      });
}

TEST(MozPromise, TrackDisconnectReleasesCapture)
{
  bool destroyed = false;
  bool called = false;
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue, &destroyed, &called] {
    RefPtr<MediaRawData> sample = new InvokeAsyncSample(&destroyed);
    RefPtr<TestPromise::Private> pending = new TestPromise::Private(__func__);
    MozPromiseRequestHolder<TestPromise> holder;
    pending->Then(queue, __func__,
      [sample, &called](int) { called = true; },
      [sample, &called](double) { called = true; })->Track(holder);
    sample = nullptr;
    EXPECT_FALSE(destroyed);
    holder.Disconnect();
    EXPECT_TRUE(destroyed);
    pending->Resolve(42, __func__);
    // Dispatch behind the disconnected resolution to inspect the real result.
    RunOnTaskQueue(queue, [queue, &called] {
      EXPECT_FALSE(called);
      queue->BeginShutdown();
    });
  });
}


TEST(MozPromise, HolderCopiesExplicitBatch)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue] {
    using BatchPromise = MozPromise<nsTArray<int>, int, true>;
    MozPromiseHolder<BatchPromise> holder;
    RefPtr<BatchPromise> p = holder.Ensure(__func__);
    nsTArray<int> values;
    values.AppendElement(42);
    holder.ResolveIfExists(values, __func__);
    EXPECT_EQ(values.Length(), 1U);
    p->Then(queue, __func__, [queue](const nsTArray<int>& aValues) {
      EXPECT_EQ(aValues.Length(), 1U);
      EXPECT_EQ(aValues[0], 42);
      queue->BeginShutdown();
    }, [queue]() { ADD_FAILURE(); queue->BeginShutdown(); });
  });
}

TEST(MozPromise, HolderMovesRejection)
{
  AutoTaskQueue atq;
  RefPtr<TaskQueue> queue = atq.Queue();
  RunOnTaskQueue(queue, [queue] {
    using MovePromise = MozPromise<int, nsTArray<int>, true>;
    MozPromiseHolder<MovePromise> holder;
    RefPtr<MovePromise> p = holder.Ensure(__func__);
    nsTArray<int> error;
    error.AppendElement(42);
    const int* allocation = error.Elements();
    holder.RejectIfExists(Move(error), __func__);
    EXPECT_TRUE(error.IsEmpty());
    p->Then(queue, __func__,
      [queue]() { ADD_FAILURE(); queue->BeginShutdown(); },
      [queue, allocation](const nsTArray<int>& aError) {
        EXPECT_EQ(aError.Elements(), allocation);
        EXPECT_EQ(aError[0], 42);
        queue->BeginShutdown();
      });
  });
}

#undef DO_FAIL
