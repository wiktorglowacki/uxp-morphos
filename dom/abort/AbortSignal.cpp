/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "AbortSignal.h"

#include <algorithm>

#include "mozilla/Atomics.h"
#include "mozilla/Services.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/dom/Event.h"
#include "mozilla/dom/AbortSignalBinding.h"
#include "mozilla/dom/DOMException.h"
#include "mozilla/dom/Promise.h"
#include "mozilla/dom/ScriptSettings.h"
#include "mozilla/dom/ToJSValue.h"
#include "nsComponentManagerUtils.h"
#include "nsIObserver.h"
#include "nsIObserverService.h"
#include "nsITimer.h"
#include "nsProxyRelease.h"
#include "nsThreadUtils.h"
#include "WorkerHolder.h"
#include "WorkerPrivate.h"
#include "Workers.h"

namespace mozilla {
namespace dom {

class AbortSignalTimeoutCallback final : public nsITimerCallback
                                       , public nsIObserver
{
public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSITIMERCALLBACK
  NS_DECL_NSIOBSERVER

  explicit AbortSignalTimeoutCallback(AbortSignal* aSignal)
    : mSignal(aSignal)
    , mMainThreadTarget(do_GetMainThread())
    , mObservingShutdown(false)
  {
    MOZ_ASSERT(NS_IsMainThread());
  }

  void RegisterShutdownObserver()
  {
    MOZ_ASSERT(NS_IsMainThread());
    if (nsCOMPtr<nsIObserverService> os = mozilla::services::GetObserverService()) {
      if (NS_SUCCEEDED(os->AddObserver(this, NS_XPCOM_SHUTDOWN_OBSERVER_ID, false))) {
        mObservingShutdown = true;
      }
    }
  }

  void Clear()
  {
    MOZ_ASSERT(NS_IsMainThread());
    UnregisterShutdownObserver();
    RefPtr<AbortSignal> signal = mSignal.forget();
  }

private:
  ~AbortSignalTimeoutCallback()
  {
    if (mSignal) {
      NS_ProxyRelease(mMainThreadTarget, mSignal.forget());
    }
  }

  void UnregisterShutdownObserver()
  {
    if (!mObservingShutdown) {
      return;
    }
    mObservingShutdown = false;
    if (nsCOMPtr<nsIObserverService> os = mozilla::services::GetObserverService()) {
      os->RemoveObserver(this, NS_XPCOM_SHUTDOWN_OBSERVER_ID);
    }
  }

  RefPtr<AbortSignal> mSignal;
  nsCOMPtr<nsIEventTarget> mMainThreadTarget;
  bool mObservingShutdown;
};

NS_IMPL_ISUPPORTS(AbortSignalTimeoutCallback, nsITimerCallback, nsIObserver)

NS_IMETHODIMP
AbortSignalTimeoutCallback::Notify(nsITimer* aTimer)
{
  MOZ_ASSERT(NS_IsMainThread());
  UnregisterShutdownObserver();
  RefPtr<AbortSignal> signal = mSignal.forget();
  if (signal) {
    signal->OnTimeout();
  }
  return NS_OK;
}

NS_IMETHODIMP
AbortSignalTimeoutCallback::Observe(nsISupports* aSubject, const char* aTopic,
                                    const char16_t* aData)
{
  MOZ_ASSERT(NS_IsMainThread());
  UnregisterShutdownObserver();
  RefPtr<AbortSignal> signal = mSignal.forget();
  if (signal) {
    signal->CancelTimeout();
  }
  return NS_OK;
}

class AbortSignalTimeoutToken final
{
public:
  NS_INLINE_DECL_THREADSAFE_REFCOUNTING(AbortSignalTimeoutToken)

  explicit AbortSignalTimeoutToken(AbortSignal* aSignal)
    : mCanceled(false)
    , mRawSignal(aSignal)
  {}

  bool IsCanceled() const
  {
    return mCanceled;
  }

  AbortSignal* TakeOnWorker()
  {
    if (mCanceled) {
      return nullptr;
    }
    mCanceled = true;
    AbortSignal* signal = mRawSignal;
    mRawSignal = nullptr;
    return signal;
  }

  void CancelOnWorker()
  {
    mCanceled = true;
    mRawSignal = nullptr;
  }

private:
  ~AbortSignalTimeoutToken() = default;

  Atomic<bool> mCanceled;
  // Dereferenced and modified exclusively on the owning worker thread.
  AbortSignal* mRawSignal;
};

class AbortSignalWorkerTimeoutTask final : public workers::WorkerTask
{
public:
  explicit AbortSignalWorkerTimeoutTask(AbortSignalTimeoutToken* aToken)
    : mToken(aToken)
  {}

  bool RunTask(JSContext* aCx) override
  {
    if (AbortSignal* rawSignal = mToken->TakeOnWorker()) {
      RefPtr<AbortSignal> signal(rawSignal);
      signal->OnTimeout();
    }
    return true;
  }

private:
  ~AbortSignalWorkerTimeoutTask() = default;

  RefPtr<AbortSignalTimeoutToken> mToken;
};

class AbortSignalWorkerTimeoutController final : public nsITimerCallback
                                               , public nsIObserver
{
public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSITIMERCALLBACK
  NS_DECL_NSIOBSERVER

  AbortSignalWorkerTimeoutController(
    workers::WorkerCrossThreadDispatcher* aDispatcher,
    AbortSignalTimeoutToken* aToken,
    uint32_t aDelayMs)
    : mDispatcher(aDispatcher)
    , mToken(aToken)
    , mStartTime(TimeStamp::Now())
    , mDelayMs(aDelayMs)
    , mObservingShutdown(false)
  {}

  bool StartFromWorker()
  {
    RefPtr<AbortSignalWorkerTimeoutController> self = this;
    return NS_SUCCEEDED(NS_DispatchToMainThread(
      NS_NewRunnableFunction([self]() { self->StartOnMainThread(); })));
  }

  void CancelFromWorker()
  {
    RefPtr<AbortSignalWorkerTimeoutController> self = this;
    NS_DispatchToMainThread(
      NS_NewRunnableFunction([self]() { self->CancelOnMainThread(); }));
  }

private:
  ~AbortSignalWorkerTimeoutController()
  {
    if (mTimer) {
      NS_ReleaseOnMainThread(mTimer.forget());
    }
  }

  void StartOnMainThread()
  {
    MOZ_ASSERT(NS_IsMainThread());
    if (mToken->IsCanceled()) {
      mDispatcher = nullptr;
      return;
    }

    nsCOMPtr<nsITimer> timer = do_CreateInstance(NS_TIMER_CONTRACTID);
    if (!timer) {
      mDispatcher = nullptr;
      return;
    }

    uint32_t remaining = mDelayMs;
    const double elapsedMs = (TimeStamp::Now() - mStartTime).ToMilliseconds();
    if (elapsedMs > 0) {
      remaining = elapsedMs >= double(mDelayMs)
                  ? 0
                  : mDelayMs - static_cast<uint32_t>(elapsedMs);
    }

    if (nsCOMPtr<nsIObserverService> os = mozilla::services::GetObserverService()) {
      if (NS_SUCCEEDED(os->AddObserver(this, NS_XPCOM_SHUTDOWN_OBSERVER_ID, false))) {
        mObservingShutdown = true;
      }
    }

    mTimer = timer;
    if (NS_FAILED(timer->InitWithCallback(this, remaining, nsITimer::TYPE_ONE_SHOT))) {
      CancelOnMainThread();
    }
  }

  void CancelOnMainThread()
  {
    MOZ_ASSERT(NS_IsMainThread());
    if (mObservingShutdown) {
      mObservingShutdown = false;
      if (nsCOMPtr<nsIObserverService> os = mozilla::services::GetObserverService()) {
        os->RemoveObserver(this, NS_XPCOM_SHUTDOWN_OBSERVER_ID);
      }
    }
    if (nsCOMPtr<nsITimer> timer = mTimer.forget()) {
      timer->Cancel();
    }
    mDispatcher = nullptr;
  }

  nsCOMPtr<nsITimer> mTimer;
  RefPtr<workers::WorkerCrossThreadDispatcher> mDispatcher;
  RefPtr<AbortSignalTimeoutToken> mToken;
  TimeStamp mStartTime;
  uint32_t mDelayMs;
  bool mObservingShutdown;
};

NS_IMPL_ISUPPORTS(AbortSignalWorkerTimeoutController,
                  nsITimerCallback, nsIObserver)

NS_IMETHODIMP
AbortSignalWorkerTimeoutController::Notify(nsITimer* aTimer)
{
  MOZ_ASSERT(NS_IsMainThread());
  RefPtr<workers::WorkerCrossThreadDispatcher> dispatcher = mDispatcher.forget();
  CancelOnMainThread();
  if (dispatcher && !mToken->IsCanceled()) {
    RefPtr<AbortSignalWorkerTimeoutTask> task =
      new AbortSignalWorkerTimeoutTask(mToken);
    dispatcher->PostTask(task);
  }
  return NS_OK;
}

NS_IMETHODIMP
AbortSignalWorkerTimeoutController::Observe(nsISupports* aSubject,
                                            const char* aTopic,
                                            const char16_t* aData)
{
  MOZ_ASSERT(NS_IsMainThread());
  CancelOnMainThread();
  return NS_OK;
}

class AbortSignalTimeoutWorkerHolder final : public workers::WorkerHolder
{
public:
  explicit AbortSignalTimeoutWorkerHolder(AbortSignal* aSignal)
    : workers::WorkerHolder(workers::WorkerHolder::AllowIdleShutdownStart)
    , mSignal(aSignal)
  {}

  bool Notify(workers::Status aStatus) override
  {
    if (aStatus >= workers::Closing && mSignal) {
      RefPtr<AbortSignal> signal = mSignal.forget();
      signal->CancelTimeout();
    }
    return true;
  }

  void Clear()
  {
    RefPtr<AbortSignal> signal = mSignal.forget();
  }

private:
  RefPtr<AbortSignal> mSignal;
};

NS_IMPL_CYCLE_COLLECTION_CLASS(AbortSignal)

NS_IMPL_CYCLE_COLLECTION_TRAVERSE_BEGIN_INHERITED(AbortSignal,
                                                  DOMEventTargetHelper)
  NS_IMPL_CYCLE_COLLECTION_TRAVERSE(mReasonObject)
NS_IMPL_CYCLE_COLLECTION_TRAVERSE_END

NS_IMPL_CYCLE_COLLECTION_UNLINK_BEGIN_INHERITED(AbortSignal,
                                                DOMEventTargetHelper)
  tmp->CancelTimeout();
  NS_IMPL_CYCLE_COLLECTION_UNLINK(mReasonObject)
NS_IMPL_CYCLE_COLLECTION_UNLINK_END

NS_INTERFACE_MAP_BEGIN_CYCLE_COLLECTION(AbortSignal)
NS_INTERFACE_MAP_END_INHERITING(DOMEventTargetHelper)

NS_IMPL_ADDREF_INHERITED(AbortSignal, DOMEventTargetHelper)
NS_IMPL_RELEASE_INHERITED(AbortSignal, DOMEventTargetHelper)

AbortSignal::AbortSignal(nsIGlobalObject* aGlobalObject,
                         bool aAborted)
  : DOMEventTargetHelper(aGlobalObject)
  , mAborted(aAborted)
{}

AbortSignal::AbortSignal(bool aAborted, nsresult aReason)
  : mAborted(aAborted)
  , mAbortReason(aReason)
{}

AbortSignal::~AbortSignal()
{
  CancelTimeout(false);
}

void
AbortSignal::DisconnectFromOwner()
{
  RefPtr<AbortSignal> pin(this);
  CancelTimeout();
  DOMEventTargetHelper::DisconnectFromOwner();
}

void
AbortSignal::CancelTimeout(bool aCanPin)
{
  nsCOMPtr<nsITimer> timer = mTimeoutTimer.forget();
  RefPtr<AbortSignalTimeoutCallback> cb = mTimeoutCallback.forget();
  RefPtr<AbortSignalTimeoutToken> token = mTimeoutWorkerToken.forget();
  RefPtr<AbortSignalWorkerTimeoutController> workerController =
    mTimeoutWorkerController.forget();
  UniquePtr<AbortSignalTimeoutWorkerHolder> holder = Move(mTimeoutWorkerHolder);

  RefPtr<AbortSignal> pin;
  if (aCanPin && (cb || holder)) {
    pin = this;
  }
  if (token) {
    token->CancelOnWorker();
  }
  if (workerController) {
    workerController->CancelFromWorker();
  }
  if (cb) {
    cb->Clear();
  }
  if (timer) {
    timer->Cancel();
  }
  if (holder) {
    holder->Clear();
    holder->ReleaseWorker();
  }
}

void
AbortSignal::OnTimeout()
{
  RefPtr<AbortSignal> pin(this);
  CancelTimeout();
  Abort(NS_ERROR_DOM_TIMEOUT_ERR);
}

DOMException*
AbortSignal::ReasonObject()
{
  MOZ_ASSERT(mAborted);
  if (!mReasonObject) {
    mReasonObject = DOMException::Create(mAbortReason);
  }
  return mReasonObject;
}

void
AbortSignal::GetReason(JSContext* aCx, JS::MutableHandle<JS::Value> aValue,
                       ErrorResult& aRv)
{
  aRv.MightThrowJSException();
  if (!mAborted) {
    aValue.setUndefined();
    return;
  }

  DOMException* reason = ReasonObject();
  if (nsIGlobalObject* owner = GetOwnerGlobal()) {
    if (JSObject* ownerGlobal = owner->GetGlobalJSObject()) {
      bool ok;
      {
        JSAutoCompartment ac(aCx, ownerGlobal);
        ok = ToJSValue(aCx, reason, aValue);
      }
      if (!ok || !JS_WrapValue(aCx, aValue)) {
        aRv.StealExceptionFromJSContext(aCx);
      }
      return;
    }
  }

  if (!ToJSValue(aCx, reason, aValue)) {
    aRv.StealExceptionFromJSContext(aCx);
  }
}

void
AbortSignal::ThrowReason(JSContext* aCx, ErrorResult& aRv)
{
  JS::Rooted<JS::Value> value(aCx);
  GetReason(aCx, &value, aRv);
  if (!aRv.Failed()) {
    aRv.ThrowJSException(aCx, value);
  }
}

void
AbortSignal::RejectPromise(Promise* aPromise)
{
  AutoJSAPI jsapi;
  if (!jsapi.Init(aPromise->GetParentObject())) {
    aPromise->MaybeReject(mAbortReason);
    return;
  }
  ErrorResult rv;
  ThrowReason(jsapi.cx(), rv);
  aPromise->MaybeReject(rv);
}

JSObject*
AbortSignal::WrapObject(JSContext* aCx, JS::Handle<JSObject*> aGivenProto)
{
  return AbortSignalBinding::Wrap(aCx, this, aGivenProto);
}

already_AddRefed<AbortSignal> AbortSignal::Abort(GlobalObject& aGlobal) {
  nsCOMPtr<nsIGlobalObject> global = do_QueryInterface(aGlobal.GetAsSupports());
  RefPtr<AbortSignal> abortSignal = new AbortSignal(global, true);
  return abortSignal.forget();
}

already_AddRefed<AbortSignal> AbortSignal::Timeout(GlobalObject& aGlobal, uint64_t aMilliseconds) {
  nsCOMPtr<nsIGlobalObject> global = do_QueryInterface(aGlobal.GetAsSupports());
  RefPtr<AbortSignal> abortSignal = new AbortSignal(global, false);

  const uint64_t maxDelay = static_cast<uint64_t>(DELAY_INTERVAL_LIMIT) - 1;
  const uint32_t delay =
    static_cast<uint32_t>(std::min<uint64_t>(aMilliseconds, maxDelay));

  if (!NS_IsMainThread()) {
    workers::WorkerPrivate* workerPrivate =
      workers::GetCurrentThreadWorkerPrivate();
    if (!workerPrivate) {
      return abortSignal.forget();
    }

    RefPtr<workers::WorkerCrossThreadDispatcher> dispatcher =
      workerPrivate->GetCrossThreadDispatcher();
    if (!dispatcher) {
      return abortSignal.forget();
    }

    UniquePtr<AbortSignalTimeoutWorkerHolder> workerHolder =
      MakeUnique<AbortSignalTimeoutWorkerHolder>(abortSignal);
    if (!workerHolder->HoldWorker(workerPrivate, workers::Closing)) {
      workerHolder->Clear();
      return abortSignal.forget();
    }

    RefPtr<AbortSignalTimeoutToken> token =
      new AbortSignalTimeoutToken(abortSignal);
    RefPtr<AbortSignalWorkerTimeoutController> controller =
      new AbortSignalWorkerTimeoutController(dispatcher, token, delay);

    abortSignal->mTimeoutWorkerToken = token;
    abortSignal->mTimeoutWorkerController = controller;
    abortSignal->mTimeoutWorkerHolder = Move(workerHolder);

    if (!controller->StartFromWorker()) {
      abortSignal->CancelTimeout();
    }
    return abortSignal.forget();
  }

  nsCOMPtr<nsITimer> timer = do_CreateInstance(NS_TIMER_CONTRACTID);
  if (!timer) {
    return abortSignal.forget();
  }

  RefPtr<AbortSignalTimeoutCallback> callback =
    new AbortSignalTimeoutCallback(abortSignal);
  callback->RegisterShutdownObserver();
  abortSignal->mTimeoutTimer = timer;
  abortSignal->mTimeoutCallback = callback;

  if (NS_FAILED(timer->InitWithCallback(callback, delay, nsITimer::TYPE_ONE_SHOT))) {
    abortSignal->CancelTimeout();
  }

  return abortSignal.forget();
}

bool
AbortSignal::Aborted() const
{
  return mAborted;
}

void
AbortSignal::Abort(nsresult aReason)
{
  // Re-entrancy guard
  if (mAborted) {
    return;
  }
  mAborted = true;
  mAbortReason = aReason;

  // We might be deleted as a result of cancelling our timer or aborting a
  // follower, so ensure we stay alive until dispatch completes.
  RefPtr<AbortSignal> pinThis = this;
  CancelTimeout();

  // Snapshot followers so Unfollow() during Aborted() cannot skip siblings.
  nsTArray<Follower*> followers;
  followers.AppendElements(mFollowers);
  for (Follower* follower : followers) {
    if (mFollowers.Contains(follower)) {
      follower->Aborted();
    }
  }

  EventInit init;
  init.mBubbles = false;
  init.mCancelable = false;

  RefPtr<Event> event =
    Event::Constructor(this, NS_LITERAL_STRING("abort"), init);
  event->SetTrusted(true);

  bool dummy;
  DispatchEvent(event, &dummy);
}

void
AbortSignal::AddFollower(AbortSignal::Follower* aFollower)
{
  MOZ_DIAGNOSTIC_ASSERT(aFollower);
  if (!mFollowers.Contains(aFollower)) {
    mFollowers.AppendElement(aFollower);
  }
}

void
AbortSignal::RemoveFollower(AbortSignal::Follower* aFollower)
{
  MOZ_DIAGNOSTIC_ASSERT(aFollower);
  mFollowers.RemoveElement(aFollower);
}

// AbortSignal::Follower
// ----------------------------------------------------------------------------

AbortSignal::Follower::~Follower()
{
  Unfollow();
}

void
AbortSignal::Follower::Follow(AbortSignal* aSignal)
{
  MOZ_DIAGNOSTIC_ASSERT(aSignal);

  Unfollow();

  mFollowingSignal = aSignal;
  aSignal->AddFollower(this);
}

void
AbortSignal::Follower::Unfollow()
{
  if (mFollowingSignal) {
    mFollowingSignal->RemoveFollower(this);
    mFollowingSignal = nullptr;
  }
}

} // dom namespace
} // mozilla namespace
