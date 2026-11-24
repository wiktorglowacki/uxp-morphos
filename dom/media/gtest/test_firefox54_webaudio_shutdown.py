#!/usr/bin/env python3
"""Check actual WebAudio cleanup keeps borrowed input through reader shutdown.

Uses the real MozPromise header and cleanup body with observable resource and
main-queue adapters. Native decodeAudioData validation remains a separate gate.
"""
from pathlib import Path
import argparse
import runpy

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    path = args.source or ROOT / 'dom/media/webaudio/MediaBufferDecoder.cpp'
    source = path.read_text()
    functions = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))
    body = functions['function'](source, 'Cleanup()\n', inline=True)
    # Cleanup's declaration puts void on the same line in the actual class.
    code = r'''
#include "production-MozPromise.h"
using namespace mozilla;
using ShutdownPromise=MozPromise<bool,bool,false>;
using nsIRunnable=Runnable;
template<class T> class nsCOMPtr:public RefPtr<T> {public:using RefPtr<T>::RefPtr;};
template<class F> struct FunctionRunnable:Runnable {F f;explicit FunctionRunnable(F x):f(Move(x)){}int Run()override{f();return 0;}};
template<class F> already_AddRefed<Runnable> NS_NewRunnableFunction(F f){RefPtr<Runnable> r=new FunctionRunnable<F>(Move(f));return r.forget();}
static void check(bool v,const char* m){if(!v){std::fprintf(stderr,"FAIL: %s\n",m);std::exit(1);}}
static bool readerGone=false,decoderGone=false,bufferGone=false;
static bool NS_IsMainThread(){return AbstractThread::current==AbstractThread::main;}
static void JS_free(void*,uint8_t* p){if(p){check(readerGone && decoderGone,"destroy reader and decoder before borrowed input");delete[] p;bufferGone=true;}}
class MediaDecoderReader {public:NS_INLINE_DECL_THREADSAFE_REFCOUNTING(MediaDecoderReader)~MediaDecoderReader(){readerGone=true;}};
class BufferDecoder {public:NS_INLINE_DECL_THREADSAFE_REFCOUNTING(BufferDecoder)~BufferDecoder(){decoderGone=true;}};
class MediaDecodeTask {
public:
 CLEANUP_BODY
 RefPtr<MediaDecoderReader> mDecoderReader;
 RefPtr<BufferDecoder> mBufferDecoder;
 RefPtr<ShutdownPromise> mShutdownPromise;
 uint8_t* mBuffer=nullptr;
};
static void runCase(bool reject,bool hasShutdown){
 RefPtr<AbstractThread> queue=new AbstractThread;AbstractThread::main=queue;AbstractThread::current=queue;
 readerGone=decoderGone=bufferGone=false;
 RefPtr<ShutdownPromise::Private> pending=new ShutdownPromise::Private("reader shutdown");
 {
  MediaDecodeTask task;task.mDecoderReader=new MediaDecoderReader;task.mBufferDecoder=new BufferDecoder;task.mBuffer=new uint8_t[4];
  if(hasShutdown)task.mShutdownPromise=pending;
  task.Cleanup();
  if(hasShutdown)check(!readerGone && !decoderGone && !bufferGone,"borrowed WebAudio input must outlive pending reader shutdown");
  else check(readerGone && decoderGone && bufferGone,"pre-initialization failure cleans up immediately");
 }
 if(reject)pending->Reject(false,"shutdown failure");else pending->Resolve(true,"shutdown complete");
 queue->Run();check(readerGone && decoderGone && bufferGone,"all resources release after resolve/reject");
 AbstractThread::main=nullptr;AbstractThread::current=nullptr;
}
int main(){runCase(false,true);runCase(true,true);runCase(false,false);std::puts("PASS: actual WebAudio cleanup after shutdown resolve/reject and initialization failure");}
'''.replace('CLEANUP_BODY', body)
    helper = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_invokeasync.py'))
    helper['run_probe']((ROOT / 'xpcom/threads/MozPromise.h').read_text(), code,
                        ['-fsanitize=address,undefined', '-fno-omit-frame-pointer'] if args.sanitize else [])


if __name__ == '__main__':
    main()
