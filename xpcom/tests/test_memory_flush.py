#!/usr/bin/env python3
"""Compile actual memory-flush methods with a controlled clock/queue/observer."""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument('--source', type=Path)
args = parser.parse_args()
path = args.source or Path(__file__).resolve().parents[1] / 'base/nsMemoryImpl.cpp'
source = path.read_text()


def method(signature):
    start = source.index(signature)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


body = '\n'.join(method(s) for s in [
    'nsMemoryImpl::HeapMinimize(bool aImmediate)',
    'nsMemoryImpl::FlushMemory(const char16_t* aReason, bool aImmediate)',
    'nsMemoryImpl::RunFlushers(const char16_t* aReason)',
    'nsMemoryImpl::FlushEvent::Run()',
])
# Definitions all return nsresult in production (NS_IMETHODIMP aliases it).
body = body.replace('nsMemoryImpl::', 'nsresult nsMemoryImpl::')
harness = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
typedef int nsresult;
typedef uint32_t PRIntervalTime;
static const nsresult NS_OK=0, NS_ERROR_FAILURE=1;
#define NS_FAILED(rv) ((rv)!=NS_OK)
#define NS_SUCCEEDED(rv) ((rv)==NS_OK)
#define NS_ERROR(message) ((void)0)
static bool mainThread=true;
static PRIntervalTime clockNow;
static bool NS_IsMainThread(){return mainThread;}
static PRIntervalTime PR_IntervalNow(){return clockNow;}
static uint32_t PR_IntervalToMicroseconds(PRIntervalTime x){return x;}
struct nsISupports {};
struct nsIRunnable { virtual nsresult Run()=0; };
struct nsIObserver : nsISupports {
  nsresult Observe(nsISupports*, const char*, const char16_t*);
};
template<class T> struct nsCOMPtr {
  T* p=nullptr;
  nsCOMPtr()=default;
  nsCOMPtr(T* value):p(value){}
  T* operator->(){return p;}
  operator bool() const{return p!=nullptr;}
  operator T*() const{return p;}
  nsCOMPtr& operator=(T* value){p=value;return *this;}
};
template<class T> T** getter_AddRefs(nsCOMPtr<T>& p){return &p.p;}
static nsIObserver observer;
static nsIObserver* do_QueryInterface(nsCOMPtr<nsISupports>& p){return static_cast<nsIObserver*>(p.p);}
struct nsISimpleEnumerator {
  bool used=false;
  nsresult HasMoreElements(bool* b){*b=!used;return NS_OK;}
  void GetNext(nsISupports** p){used=true;*p=&observer;}
};
static nsISimpleEnumerator enumerator;
struct nsIObserverService {
  void EnumerateObservers(const char*,nsISimpleEnumerator** p){enumerator.used=false;*p=&enumerator;}
};
namespace mozilla { namespace services {
static nsIObserverService service;
static bool available=true;
static nsIObserverService* GetObserverService(){return available?&service:nullptr;}
}}
static nsIRunnable* queued=nullptr;
static int dispatches, flushes, dispatchMode;
static void (*observerHook)()=nullptr;
static void (*afterRunHook)()=nullptr;
static const char16_t* observedReason;
nsresult nsIObserver::Observe(nsISupports*,const char*,const char16_t* reason){
  ++flushes;observedReason=reason;if(observerHook)observerHook();return NS_OK;
}
static nsresult NS_DispatchToMainThread(nsIRunnable* event){
  ++dispatches;
  if(dispatchMode==1)return NS_ERROR_FAILURE;
  if(dispatchMode==2){event->Run();if(afterRunHook)afterRunHook();return NS_OK;}
  assert(!queued);queued=event;return NS_OK;
}
struct nsMemoryImpl {
  nsresult HeapMinimize(bool);
  nsresult FlushMemory(const char16_t*,bool);
  nsresult RunFlushers(const char16_t*);
  struct FlushEvent : nsIRunnable {const char16_t* mReason=nullptr;nsresult Run() override;};
  static std::atomic<bool> sIsFlushing;
  static PRIntervalTime sLastFlushTime;
  static FlushEvent sFlushEvent;
};
std::atomic<bool> nsMemoryImpl::sIsFlushing{false};
PRIntervalTime nsMemoryImpl::sLastFlushTime;
nsMemoryImpl::FlushEvent nsMemoryImpl::sFlushEvent;
static nsMemoryImpl sGlobalMemory;
''' + body + r'''
static void reset(){
  assert(!queued);nsMemoryImpl::sIsFlushing=false;nsMemoryImpl::sLastFlushTime=0;
  mainThread=true;clockNow=10000;dispatchMode=0;dispatches=flushes=0;
  observerHook=afterRunHook=nullptr;observedReason=nullptr;
  mozilla::services::available=true;
}
static void runQueued(){auto event=queued;queued=nullptr;assert(event);assert(event->Run()==NS_OK);}
static void recursiveRequest(){assert(sGlobalMemory.HeapMinimize(true)==NS_OK);}
static void nextRequest(){
  afterRunHook=nullptr;dispatchMode=0;clockNow+=5000;
  assert(sGlobalMemory.HeapMinimize(false)==NS_OK);
}
int main(){
  reset();assert(sGlobalMemory.HeapMinimize(true)==NS_OK);
  assert(flushes==1&&!nsMemoryImpl::sIsFlushing&&observedReason);
  assert(nsMemoryImpl::sLastFlushTime==clockNow);
  reset();mainThread=false;assert(sGlobalMemory.HeapMinimize(true)==NS_ERROR_FAILURE);
  assert(!flushes&&!dispatches&&!nsMemoryImpl::sIsFlushing&&nsMemoryImpl::sLastFlushTime==0);
  reset();assert(sGlobalMemory.HeapMinimize(false)==NS_OK);
  assert(queued&&dispatches==1&&nsMemoryImpl::sIsFlushing&&!flushes);
  clockNow+=5000;assert(sGlobalMemory.HeapMinimize(false)==NS_OK);
  assert(sGlobalMemory.HeapMinimize(true)==NS_OK);
  assert(dispatches==1&&nsMemoryImpl::sLastFlushTime==10000);
  runQueued();assert(flushes==1&&!nsMemoryImpl::sIsFlushing);
  // A throttled request must not disable all later attempts.
  for(unsigned elapsed : {0u,1u,1000u}){
    reset();nsMemoryImpl::sLastFlushTime=clockNow-elapsed;
    assert(sGlobalMemory.HeapMinimize(false)==NS_OK);
    assert(!queued&&!dispatches&&!nsMemoryImpl::sIsFlushing);
    assert(sGlobalMemory.HeapMinimize(true)==NS_OK&&flushes==1);
    clockNow+=5000;assert(sGlobalMemory.HeapMinimize(false)==NS_OK);
    runQueued();assert(flushes==2&&!nsMemoryImpl::sIsFlushing);
  }
  // Keep the existing microsecond boundary; do not silently retune it.
  reset();nsMemoryImpl::sLastFlushTime=clockNow-1001;
  assert(sGlobalMemory.HeapMinimize(false)==NS_OK&&queued);runQueued();
  reset();dispatchMode=1;assert(sGlobalMemory.HeapMinimize(false)==NS_ERROR_FAILURE);
  assert(!queued&&dispatches==1&&!nsMemoryImpl::sIsFlushing);
  assert(sGlobalMemory.HeapMinimize(true)==NS_OK&&flushes==1);
  dispatchMode=0;clockNow+=5000;assert(sGlobalMemory.HeapMinimize(false)==NS_OK);
  runQueued();assert(flushes==2&&!nsMemoryImpl::sIsFlushing);
  reset();observerHook=recursiveRequest;
  assert(sGlobalMemory.HeapMinimize(true)==NS_OK&&flushes==1);
  assert(!nsMemoryImpl::sIsFlushing);
  reset();mozilla::services::available=false;
  assert(sGlobalMemory.HeapMinimize(true)==NS_OK&&!nsMemoryImpl::sIsFlushing);
  // Completion and a new producer may occur before Dispatch returns.
  reset();dispatchMode=2;afterRunHook=nextRequest;
  assert(sGlobalMemory.HeapMinimize(false)==NS_OK);
  assert(nsMemoryImpl::sLastFlushTime==15000&&queued&&nsMemoryImpl::sIsFlushing);
  runQueued();assert(flushes==2&&!nsMemoryImpl::sIsFlushing);
  reset();clockNow=100;nsMemoryImpl::sLastFlushTime=UINT32_MAX-2000;
  assert(sGlobalMemory.HeapMinimize(false)==NS_OK&&queued);runQueued();
  puts("PASS actual HeapMinimize/FlushMemory/RunFlushers/FlushEvent: immediate,coalescing,throttle,retry,dispatchfailure,reentrancy,missingservice,completion-order,rollover");
}
'''
with tempfile.TemporaryDirectory(prefix='memory-flush-', dir=os.environ.get('TMPDIR')) as tmp:
    cpp = Path(tmp) / 'test.cpp'
    exe = Path(tmp) / 'test'
    cpp.write_text(harness)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
