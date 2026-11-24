#!/usr/bin/env python3
"""Run actual Benchmark consumer methods with bounded queue/codec adapters."""
from pathlib import Path
import argparse
import runpy

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--old-init', type=Path)
    parser.add_argument('--old-shutdown', type=Path)
    parser.add_argument('--old-input', type=Path)
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    source = (ROOT / 'dom/media/Benchmark.cpp').read_text()
    functions = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))
    method = functions['function']
    code = r'''
#include "production-MozPromise.h"
using namespace mozilla;
using MediaResult=int;
using ShutdownPromise=MozPromise<bool,bool,false>;
static void check(bool v,const char* m){if(!v){std::fprintf(stderr,"FAIL: %s\n",m);std::exit(1);}}
template<class F>struct Task:Runnable{F f;explicit Task(F x):f(Move(x)){}int Run()override{f();return 0;}};
template<class F>already_AddRefed<Runnable> NS_NewRunnableFunction(F f){RefPtr<Runnable> p=new Task<F>(Move(f));return p.forget();}
struct Queue:AbstractThread {
 Queue* AsTaskQueue(){return this;}int shutdowns=0;
 RefPtr<ShutdownPromise> BeginShutdown(){++shutdowns;return ShutdownPromise::CreateAndResolve(true,"queue shutdown");}
 void AwaitShutdownAndIdle(){Run();}
};
struct TimeDuration{double value=0;double ToSeconds()const{return value;}bool operator>=(TimeDuration o)const{return value>=o.value;}};
struct TimeStamp{static TimeStamp Now(){return {};}friend TimeDuration operator-(TimeStamp,TimeStamp){return {};}};
struct TrackInfo{
 enum TrackType{kVideoTrack};int marker=42;
 UniquePtr<TrackInfo> Clone()const{return UniquePtr<TrackInfo>(new TrackInfo(*this));}
};
struct MediaDataDecoder{
 using DecodedData=nsTArray<int>;using DecodePromise=MozPromise<DecodedData,MediaResult,true>;
 using FlushPromise=MozPromise<bool,MediaResult,true>;using InitPromise=MozPromise<TrackInfo::TrackType,MediaResult,true>;
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(MediaDataDecoder)
 MediaDataDecoder(const TrackInfo& c,Queue* q,bool fail):config(&c),queue(q),failure(fail){}
 RefPtr<InitPromise> Init(){return failure?InitPromise::CreateAndReject(-1,"init failure"):InitPromise::CreateAndResolve(TrackInfo::kVideoTrack,"init");}
 RefPtr<DecodePromise> Decode(int){
  check(!pending,"single pending decode");pending=true;RefPtr<MediaDataDecoder> self=this;
  return InvokeAsync(queue,"decode",[self](){check(self->config->marker==42,"owned metadata alive during queued decode");self->pending=false;DecodedData out;out.AppendElement(1);return DecodePromise::CreateAndResolve(Move(out),"decoded");});
 }
 RefPtr<DecodePromise> Drain(){check(!pending,"drain must wait for the final decode promise");return DecodePromise::CreateAndResolve(DecodedData(),"drained");}
 RefPtr<FlushPromise> Flush(){return failure?FlushPromise::CreateAndReject(-1,"flush failure"):FlushPromise::CreateAndResolve(true,"flush");}
 RefPtr<ShutdownPromise> Shutdown(){RefPtr<MediaDataDecoder> self=this;return InvokeAsync(queue,"shutdown",[self](){check(self->config->marker==42,"metadata held until decoder shutdown");return ShutdownPromise::CreateAndResolve(true,"closed");});}
 const TrackInfo* config;RefPtr<Queue> queue;bool failure,pending=false;
};
struct Params{const TrackInfo& info;Queue* queue;};
struct PDMFactory{
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(PDMFactory)
 inline static bool supported=true,failure=false;
 RefPtr<MediaDataDecoder> CreateDecoder(Params p){return supported?RefPtr<MediaDataDecoder>(new MediaDataDecoder(p.info,p.queue,failure)):nullptr;}
};
struct Demuxer{NS_INLINE_DECL_THREADSAFE_REFCOUNTING(Demuxer)void Reset(){}void BreakCycles(){}};
struct Benchmark{
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(Benchmark)
 explicit Benchmark(Queue* q):queue(q){}
 Queue* Thread(){return queue;}void Dispose(){++disposed;}void ReturnResult(uint32_t n){++results;fps=n;}
 void Dispatch(already_AddRefed<Runnable> r){queue->Dispatch(Move(r));}
 struct Parameters{int32_t mFramesToMeasure=3;uint32_t mStartupFrame=0;TimeDuration mTimeout{100};bool mStopAtFrame=false;}mParameters;
 RefPtr<Queue> queue;int disposed=0,results=0;uint32_t fps=0;
};
class BenchmarkPlayback{
public:
 BenchmarkPlayback(Benchmark* b,Queue* p,Queue* c):mMainThreadState(b),playback(p),mDecoderTaskQueue(c){mSamples.AppendElement(1);}
 bool OnThread(){return true;}Queue* Thread(){return playback;}
 void InitDecoder(TrackInfo&&);void MainThreadShutdown();void FinalizeShutdown();
 void InputExhausted();void Output(const MediaDataDecoder::DecodedData&);
 Benchmark* mMainThreadState;RefPtr<Queue> playback,mDecoderTaskQueue;
 RefPtr<MediaDataDecoder> mDecoder;UniquePtr<TrackInfo> mDecoderInfo;
 RefPtr<Demuxer> mTrackDemuxer;nsTArray<int> mSamples;size_t mSampleIndex=0;
 Maybe<TimeStamp> mDecodeStartTime;uint32_t mFrameCount=0;bool mFinished=false,mDrained=false;
};
INIT
SHUTDOWN
FINALIZE
INPUT
OUTPUT
static void pump(Queue* p,Queue* c,Queue* owner){for(int n=0;n<8;n++){c->Run();p->Run();owner->Run();}}
static void runCase(bool supported,bool failure){
 RefPtr<Queue> owner=new Queue,play=new Queue,codec=new Queue;
 RefPtr<Benchmark> main=new Benchmark(owner);BenchmarkPlayback state(main,play,codec);
 PDMFactory::supported=supported;PDMFactory::failure=failure;
 {TrackInfo temporary;state.InitDecoder(Move(temporary));if(supported)check(state.mDecoderInfo && state.mDecoderInfo->marker==42,"benchmark must own temporary decoder configuration");}
 pump(play,codec,owner);
 check(main->disposed==1 && codec->shutdowns==1,"missing/failed/successful decoder all dispose and close their queues once");
 check(!state.mDecoder && !state.mDecoderInfo,"decoder configuration released after shutdown");
}
static void batchThreshold(){
 RefPtr<Queue> owner=new Queue,play=new Queue,codec=new Queue;RefPtr<Benchmark> main=new Benchmark(owner);
 BenchmarkPlayback state(main,play,codec);MediaDataDecoder::DecodedData frames;
 for(int n=0;n<4;n++)frames.AppendElement(1);
 state.Output(frames);pump(play,codec,owner);
 check(state.mFinished && main->results==1 && main->fps==0,"batch crossing threshold finishes; zero elapsed time has a bounded FPS");
}
int main(){runCase(false,false);runCase(true,true);runCase(true,false);batchThreshold();std::puts("PASS: actual benchmark metadata lifetime, failure disposal, serial drain and batched frame threshold");}
'''
    for key, name, control in [('INIT', 'InitDecoder', args.old_init), ('SHUTDOWN', 'MainThreadShutdown', args.old_shutdown),
                               ('FINALIZE', 'FinalizeShutdown', None), ('INPUT', 'InputExhausted', args.old_input), ('OUTPUT', 'Output', None)]:
        text = control.read_text() if control else source
        code = code.replace(key, method(text, 'BenchmarkPlayback::' + name + '('))
    helper = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_invokeasync.py'))
    helper['run_probe']((ROOT / 'xpcom/threads/MozPromise.h').read_text(), code,
                        ['-fsanitize=address,undefined', '-fno-omit-frame-pointer'] if args.sanitize else [])


if __name__ == '__main__':
    main()
