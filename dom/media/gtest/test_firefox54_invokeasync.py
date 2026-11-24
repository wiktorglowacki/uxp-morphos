#!/usr/bin/env python3
"""Check the actual MozPromise header and argument storage on a host queue.

Uses production mfbt ownership/types and the whole MozPromise implementation.
Queue scheduling, XPCOM refcount macros, mutex and array services are bounded
host adapters. Registered TestMozPromise.cpp uses actual native services and
MediaRawData; passing this check does not claim native runtime qualification.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]

PREAMBLE = r'''
#include <vector>
#include <deque>
#include <memory>
#include <mutex>
#include <cstdio>
#include "mozilla/RefPtr.h"
#include "mozilla/UniquePtr.h"
#include "mozilla/IndexSequence.h"
#include "mozilla/Tuple.h"
#define MOZ_COUNT_CTOR(x)
#define MOZ_COUNT_DTOR(x)
#define NS_IMETHOD virtual int
#define NS_OK 0
#define NS_INLINE_DECL_THREADSAFE_REFCOUNTING(T) public: void AddRef() { ++refs; } void Release() { if (!--refs) delete this; } private: int refs = 0; public:
using nsresult = int;
template<class T> already_AddRefed<T> dont_AddRef(T* p) { return already_AddRefed<T>(p); }
template<class T> class nsCOMPtr;
template<class T> using nsAutoPtr = std::unique_ptr<T>;
namespace mozilla {
struct Runnable { NS_INLINE_DECL_THREADSAFE_REFCOUNTING(Runnable) virtual ~Runnable() {} virtual int Run() = 0; };
struct AbstractThread {
 virtual ~AbstractThread() = default;
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(AbstractThread)
 enum DispatchFailureHandling { DontAssertDispatchSuccess };
 inline static AbstractThread* current = nullptr;
 inline static AbstractThread* main = nullptr;
 static AbstractThread* GetCurrent() { return current; }
 static AbstractThread* MainThread() { return main; }
 bool eager = false;
 std::deque<RefPtr<Runnable>> tasks;
 bool IsCurrentThreadIn() const { return true; }
 bool IsDispatchReliable() const { return true; }
 void Dispatch(already_AddRefed<Runnable> r, DispatchFailureHandling = DontAssertDispatchSuccess) {
  RefPtr<Runnable> task(std::move(r)); if(eager) task->Run(); else tasks.push_back(task);
 }
 void Run() { auto previous=current;current=this; while(!tasks.empty()) { auto r=tasks.front();tasks.pop_front();r->Run(); } current=previous; }
};
struct Mutex { explicit Mutex(const char*) {} std::recursive_mutex mutex; void AssertCurrentThreadOwns() {} };
struct MutexAutoLock { Mutex& m; explicit MutexAutoLock(Mutex& v):m(v) {m.mutex.lock();} ~MutexAutoLock(){m.mutex.unlock();} };
struct Monitor { void AssertCurrentThreadOwns() {} };
struct LazyLogModule {};
}
#define MOZ_LOG(...) do {} while(0)
template<class T> struct nsTArray {
 std::vector<T> v;
 bool IsEmpty() const {return v.empty();} size_t Length()const{return v.size();}
 void SetLength(size_t n){v.resize(n);} void Clear(){v.clear();}
 template<class U> void AppendElement(U&& x){v.emplace_back(std::forward<U>(x));}
 T& operator[](size_t n){return v[n];} const T& operator[](size_t n)const{return v[n];}
 auto begin()->decltype(v.begin()){return v.begin();} auto end()->decltype(v.end()){return v.end();}
};
'''

TEST = r'''
#include "production-MozPromise.h"
using namespace mozilla;
using Promise = MozPromise<int, int, false>;
static void check(bool v,const char* m){if(!v){std::fprintf(stderr,"FAIL: %s\n",m);std::exit(1);}}
struct Sample {
 int refs=0; bool& destroyed;
 explicit Sample(bool& d):destroyed(d){} ~Sample(){destroyed=true;}
 void AddRef(){++refs;}void Release(){if(!--refs)delete this;}
};
struct ExplicitCopy {
 int value=42; inline static int copies=0; ExplicitCopy()=default;
 explicit ExplicitCopy(const ExplicitCopy& o):value(o.value){++copies;}
 ExplicitCopy(ExplicitCopy&& o):value(o.value){o.value=0;}
 ExplicitCopy& operator=(const ExplicitCopy&)=default;
};
struct Target {
 int refs=0; void AddRef(){++refs;}void Release(){if(!--refs)delete this;}
 RefPtr<Promise> Read(Sample*){return Promise::CreateAndResolve(42,"sample");}
 RefPtr<Promise> Take(UniquePtr<int> v){return Promise::CreateAndResolve(*v,"move");}
};
int main(){
 RefPtr<AbstractThread> queue=new AbstractThread;
 RefPtr<AbstractThread> observer=new AbstractThread;
 bool destroyed=false;
 RefPtr<Sample> sample=new Sample(destroyed);
 RefPtr<Target> target=new Target;
 auto held=RAW_CALL;
 sample=nullptr;
 check(!destroyed,"queued raw sample must retain its last reference");
 int value=0;held->Then(observer,"observe raw",[&](int n){value=n;},[](){std::abort();});
 queue->Run();observer->Run();
 check(destroyed && value==42,"raw sample release and proxy value");
 std::puts("PASS: queued raw sample ownership, release and proxy delivery");
 OWNERSHIP_TESTS
 // Simulate the response thread completing immediately while the caller has
 // not yet obtained/attached its completion promise. This is a permitted order.
 queue->eager=true;
 RefPtr<Promise> p=Promise::CreateAndResolve(42,"start");
 RefPtr<Promise> completion=p->Then(queue,"first",[](int n)->RefPtr<Promise>{
   return Promise::CreateAndResolve(n*2,"second");
 },[]()->RefPtr<Promise>{std::abort();})->CompletionPromise();
 int delivered=0;
 completion->Then(observer,"observe",[&](int n){delivered=n;},[](){std::abort();});
 observer->Run();
 check(delivered==84,"completion must exist before response thread executes");
 std::puts("PASS: actual MozPromise completion survives earliest legal dispatch");
 NEW_TESTS
}
'''

NEW_TESTS = r'''
 queue->eager=false;
 int rejected=0;
 Promise::CreateAndReject(13,"reject")->Then(queue,"single",[&](const Promise::ResolveOrRejectValue& v){
  check(v.IsReject(),"single callback rejects");rejected=v.RejectValue();
 })->Then(observer,"forward",[](int){std::abort();},[&](int n){check(n==13,"rejection chain");});
 queue->Run();observer->Run();check(rejected==13,"single callback receives error");
 bool called=false;
 RefPtr<Promise::Private> pending=new Promise::Private("pending");
 MozPromiseRequestHolder<Promise> holder;
 pending->Then(queue,"cancel",[&](int){called=true;},[&](int){called=true;})->Track(holder);
 holder.Disconnect();pending->Resolve(1,"settle");queue->Run();check(!called,"disconnected callback must not run");
 using BatchPromise = MozPromise<ExplicitCopy,int,true>;
 MozPromiseHolder<BatchPromise> batchHolder;
 RefPtr<BatchPromise> batch=batchHolder.Ensure("batch");ExplicitCopy input;
 batchHolder.ResolveIfExists(input,"explicit copy");
 int copied=0;batch->Then(observer,"copy",[&](const ExplicitCopy& v){copied=v.value;},[](){std::abort();});
 using MovePromise = MozPromise<int,ExplicitCopy,true>;
 MozPromiseHolder<MovePromise> moveHolder;RefPtr<MovePromise> move=moveHolder.Ensure("move error");
 ExplicitCopy error;const int priorCopies=ExplicitCopy::copies;
 moveHolder.RejectIfExists(Move(error),"reject move");
 check(!error.value && ExplicitCopy::copies==priorCopies,"holder moves rejection without copying");
 int errorValue=0;move->Then(observer,"reject",[](){std::abort();},[&](const ExplicitCopy& v){errorValue=v.value;});
 observer->Run();check(copied==42 && errorValue==42,"holder preserves explicit-copy batch and moved rejection");
 std::puts("PASS: explicit-copy batch and moved rejection holders");
 std::puts("PASS: single callback rejection, chaining and disconnected request");
'''

OWNERSHIP_TESTS = r'''
 UniquePtr<int> moved(new int(73));
 auto movedPromise=InvokeAsync(queue,target.get(),"move",&Target::Take,Move(moved));
 check(!moved,"move-only input leaves caller");
 movedPromise->Then(observer,"moved",[&](int n){value=n;},[](){std::abort();});
 queue->Run();observer->Run();check(value==73,"move-only input reaches callee");
 destroyed=false;sample=new Sample(destroyed);
 auto lambda=InvokeAsync(queue,"lambda",[sample]()->RefPtr<Promise>{return Promise::CreateAndReject(19,"error");});
 sample=nullptr;check(!destroyed,"lambda capture owns sample");
 lambda->Then(observer,"lambda reject",[](int){std::abort();},[&](int n){value=n;});
 queue->Run();observer->Run();check(destroyed && value==19,"lambda capture release and rejection");
 std::puts("PASS: move-only argument, captured sample and rejected proxy");
 '''

def host_support():
    thread = (ROOT / 'xpcom/glue/nsThreadUtils.h').read_text()
    start = thread.index('template<typename T>\nstruct IsParameterStorageClass')
    end = thread.index('} /* namespace detail */', start)
    storage = thread[start:end] + '}\n'
    start = thread.index('// struct used to store arguments and later apply them to a method.')
    end = thread.index('template<typename Method, bool Owning', start)
    storage += 'namespace mozilla { namespace detail {\n' + thread[start:end] + '}}\n'
    return PREAMBLE + storage


def run_probe(source, code, extra_flags=()):
    with tempfile.TemporaryDirectory(prefix='bluefox54-full-promise-') as temp:
        directory = Path(temp)
        (directory / 'mozilla').mkdir()
        for path in (ROOT / 'mfbt').glob('*.h'):
            (directory / 'mozilla' / path.name).symlink_to(path)
        for name in ['AbstractThread.h', 'Logging.h', 'Mutex.h', 'Monitor.h']:
            (directory / 'mozilla' / name).write_text('')
        for name in ['nsTArray.h', 'nsThreadUtils.h']:
            (directory / name).write_text('')
        (directory / 'production-MozPromise.h').write_text(source)
        (directory / 'test.cpp').write_text(host_support() + code)
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-DNDEBUG', '-DRELEASE_OR_BETA', *extra_flags,
                        '-I' + temp, str(directory / 'test.cpp'), '-o',
                        str(directory / 'test')], check=True)
        subprocess.run([str(directory / 'test')], check=True, timeout=10)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, help='alternate MozPromise.h control')
    args = parser.parse_args()
    source = (args.source or ROOT / 'xpcom/threads/MozPromise.h').read_text()
    modern = 'struct IsMozPromise' in source
    raw = ('InvokeAsync<Sample*>(queue, target.get(), "raw", &Target::Read, sample.get())'
           if modern else 'InvokeAsync(queue, target.get(), "raw", &Target::Read, sample.get())')
    code = TEST.replace('RAW_CALL', raw)
    code = code.replace('OWNERSHIP_TESTS', OWNERSHIP_TESTS if modern else '')
    code = code.replace('NEW_TESTS', NEW_TESTS if 'class ThenCommand' in source else '')
    run_probe(source, code)


if __name__ == '__main__':
    main()
