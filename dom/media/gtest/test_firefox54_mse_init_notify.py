#!/usr/bin/env python3
"""Check the actual MSE initialization notification chain with bounded adapters.

Runnable dispatch is delayed in a host queue. Promise, metadata and DOM event
adapters check control flow; this does not exercise native threads or playback.
"""
import argparse
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-buffer', type=Path)
    parser.add_argument('--cxx', default='c++')
    args = parser.parse_args()
    function = runpy.run_path(str(ROOT/'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))['function']
    media = ROOT/'dom/media'
    buffer = function((args.source_buffer or media/'mediasource/SourceBuffer.cpp').read_text(), 'SourceBuffer::AppendDataCompletedWithSuccess(')
    decoder = function((media/'mediasource/MediaSourceDecoder.cpp').read_text(), 'MediaSourceDecoder::NotifyInitDataArrived(')
    demux = (media/'mediasource/MediaSourceDemuxer.cpp').read_text()
    notify = function(demux, 'MediaSourceDemuxer::NotifyInitDataArrived(')
    scan = function(demux, 'MediaSourceDemuxer::ScanSourceBuffersForContent(')
    reader = function((media/'MediaFormatReader.cpp').read_text(), 'MediaFormatReader::NotifyDataArrived(')
    # The actual pre-initialization return is the only reader path exercised.
    guard = reader[:reader.index('  if (mNotifyDataArrivedPromise.Exists())')]+'  ++forwarded;\n}'
    code = r'''
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <utility>
#include <vector>
#define MOZ_ASSERT(x) assert(x)
static bool NS_IsMainThread(){return true;}
static void check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL %s\n",message);std::exit(41);}}
// RefPtr's production owning capture is SDK-checked. This bounded fixture keeps
// every receiver alive until the host queue is drained; no refcount claim.
template<class T>struct RefPtr {T* p;RefPtr(T* q):p(q){}T*operator->()const{return p;}};
struct nsIRunnable {std::function<void()> run;};
static nsIRunnable* NS_NewRunnableFunction(std::function<void()> f){return new nsIRunnable{f};}
template<class T>struct nsCOMPtr {std::unique_ptr<T>p;nsCOMPtr(T*q):p(q){}T*forget(){return p.release();}};
struct Queue {std::vector<std::unique_ptr<nsIRunnable>>tasks;void Dispatch(nsIRunnable*p){tasks.emplace_back(p);}void drain(){auto current=std::move(tasks);tasks.clear();for(auto&r:current)r->run();}};
struct Track {bool present=false;};
struct MediaInfo {Track mAudio,mVideo,mCrypto;bool HasAudio()const{return mAudio.present;}bool HasVideo()const{return mVideo.present;}bool IsEncrypted()const{return mCrypto.present;}};
struct TrackBuffersManager {MediaInfo info;MediaInfo GetMetadata()const{return info;}};
struct Buffers:std::vector<TrackBuffersManager*>{bool IsEmpty()const{return empty();}};
struct Promise {bool pending=true;unsigned resolved=0;bool IsEmpty()const{return !pending;}void ResolveIfExists(int,const char*){if(pending){pending=false;resolved++;}}};
struct MonitorAutoLock {explicit MonitorAutoLock(int&){} };
static const int NS_OK=0;
struct MediaSourceDemuxer {Queue queue;Promise mInitPromise;Buffers mSourceBuffers;MediaInfo mInfo;TrackBuffersManager*mAudioTrack=nullptr,*mVideoTrack=nullptr;int mMonitor=0;unsigned scans=0;bool OnTaskQueue()const{return true;}Queue*GetTaskQueue(){return &queue;}bool ScanSourceBuffersForContent();void NotifyInitDataArrived();};
NOTIFY
SCAN
struct MediaFormatReader {bool mShutdown=false;MediaSourceDemuxer*mDemuxer=nullptr;bool mDemuxerInitDone=false;unsigned forwarded=0;bool OnTaskQueue()const{return true;}void NotifyDataArrived();};
GUARD
struct MediaSourceDecoder {MediaSourceDemuxer*mDemuxer;MediaFormatReader reader;unsigned data=0,bytes=0;explicit MediaSourceDecoder(MediaSourceDemuxer*d):mDemuxer(d){reader.mDemuxer=d;}void NotifyInitDataArrived();void NotifyDataArrived(){data++;reader.NotifyDataArrived();}void NotifyBytesDownloaded(){bytes++;}};
DECODER
struct SourceBufferAttributes {unsigned value;SourceBufferAttributes(unsigned v=0):value(v){}};
struct SourceBufferTask {struct AppendBufferResult {bool init;SourceBufferAttributes attributes;bool first()const{return init;}SourceBufferAttributes second()const{return attributes;}};};
struct SourceBuffer;
struct MediaSource {MediaSourceDecoder*decoder;unsigned activated=0;explicit MediaSource(MediaSourceDecoder*d):decoder(d){}MediaSourceDecoder*GetDecoder(){return decoder;}void SourceBufferIsActive(SourceBuffer*){activated++;}};
struct Request {unsigned completed=0;void Complete(){completed++;}};
struct SourceBuffer {bool mUpdating=true,mActive=false;MediaSource*mMediaSource;Request mPendingAppend;SourceBufferAttributes mCurrentAttributes;unsigned checked=0,stopped=0;explicit SourceBuffer(MediaSource*s):mMediaSource(s){}void CheckEndTime(){checked++;}void StopUpdating(){stopped++;mUpdating=false;}void AppendDataCompletedWithSuccess(SourceBufferTask::AppendBufferResult);};
BUFFER
int main(){
 MediaSourceDemuxer demux;TrackBuffersManager audio,video;demux.mSourceBuffers.push_back(&audio);demux.mSourceBuffers.push_back(&video);
 MediaSourceDecoder decoder(&demux);MediaSource source{&decoder};SourceBuffer first(&source),second(&source);
 audio.info.mAudio.present=true;
 first.AppendDataCompletedWithSuccess({true,{17}});
 check(!demux.queue.tasks.empty(),"first activation queues direct initialization scan despite reader init gate");
 check(decoder.reader.forwarded==0&&decoder.data==1&&decoder.bytes==1,"ordinary data path still stops at actual reader pre-init guard");
 check(first.mCurrentAttributes.value==17&&first.checked==1&&first.stopped==1&&first.mPendingAppend.completed==1,"append success completion preserved");
 demux.queue.drain();check(demux.mInitPromise.pending&&demux.mAudioTrack==&audio&&!demux.mVideoTrack,"one empty source buffer keeps init pending");
 video.info.mVideo.present=true;
 second.AppendDataCompletedWithSuccess({true,{23}});demux.queue.drain();
 check(!demux.mInitPromise.pending&&demux.mInitPromise.resolved==1&&demux.mVideoTrack==&video,"later source activation resolves pending initialization");
 first.mUpdating=true;first.AppendDataCompletedWithSuccess({true,{31}});check(demux.queue.tasks.empty()&&source.activated==2,"active source buffer does not queue duplicate initialization notification");
 SourceBuffer inactive(&source);inactive.AppendDataCompletedWithSuccess({false,{5}});check(!inactive.mActive&&decoder.data==3,"incomplete init segment does not activate or notify");
 decoder.NotifyInitDataArrived();demux.queue.drain();check(demux.mInitPromise.resolved==1,"settled init promise remains settled");
 MediaSourceDecoder detached(nullptr);detached.NotifyInitDataArrived();
 MediaSourceDemuxer empty;empty.NotifyInitDataArrived();empty.queue.drain();check(empty.mInitPromise.pending,"empty source set cannot resolve initialization");
 std::puts("PASS actual MSE initialization notification chain and guards (8 controls)");
}
'''
    for token, value in [('NOTIFY', notify), ('SCAN', scan), ('GUARD', guard), ('DECODER', decoder), ('BUFFER', buffer)]:
        code = code.replace(token, value)
    with tempfile.TemporaryDirectory(prefix='ff54-mse-init-') as temp:
        path = Path(temp);(path/'probe.cpp').write_text(code)
        subprocess.run([args.cxx,'-std=c++11',str(path/'probe.cpp'),'-o',str(path/'probe')],check=True)
        subprocess.run([str(path/'probe')],check=True)


if __name__ == '__main__':
    main()
