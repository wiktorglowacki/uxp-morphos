#!/usr/bin/env python3
"""Exercise actual wrapper construction/metadata and start-time rendezvous code.

The real MozPromise/argument storage and production start-time methods run with
bounded metadata/demuxer and queue adapters. The demuxer release assertion is
unchanged. Native browser crash recovery remains a separate qualification gate.
"""
import argparse
from pathlib import Path
import runpy

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--header', type=Path)
    args = parser.parse_args()
    source = (args.source or ROOT / 'dom/media/MediaDecoderReaderWrapper.cpp').read_text()
    header = (args.header or ROOT / 'dom/media/MediaDecoderReaderWrapper.h').read_text()
    reader = (ROOT / 'dom/media/MediaFormatReader.cpp').read_text()
    extract = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))['function']
    rendezvous = source[source.index('class StartTimeRendezvous {'):source.index('MediaDecoderReaderWrapper::MediaDecoderReaderWrapper(')]
    constructor = extract(source, 'MediaDecoderReaderWrapper::MediaDecoderReaderWrapper(')
    read = extract(source, 'MediaDecoderReaderWrapper::ReadMetadata()')
    metadata = extract(source, 'MediaDecoderReaderWrapper::OnMetadataRead(')
    force = extract(reader, 'MediaFormatReader::ForceZeroStartTime() const')
    should = extract(reader, '  bool ShouldComputeStartTime() const', inline=True)
    fields = '\n'.join(line for line in header.splitlines() if 'const bool mForceZeroStartTime;' in line)
    code = r'''
#include "production-MozPromise.h"
#include <algorithm>
#include <climits>
using namespace mozilla;
const char* gMozCrashReason=nullptr;
#define LOG(...) do {} while(0)
#define NS_WARNING(...) do {} while(0)
#define NS_ENSURE_TRUE_VOID(v) do{if(!(v))return;}while(0)
constexpr int NS_ERROR_DOM_MEDIA_CANCELED=-1,NS_ERROR_DOM_MEDIA_END_OF_STREAM=-2,NS_ERROR_DOM_MEDIA_WAITING_FOR_DATA=-3;
using MediaResult=int;
struct MediaData {NS_INLINE_DECL_THREADSAFE_REFCOUNTING(MediaData) enum Type{AUDIO_DATA,VIDEO_DATA};int64_t mTime=0;};
struct MediaInfo {bool audio=true,video=true;bool HasAudio()const{return audio;}bool HasVideo()const{return video;}};
struct MetadataHolder {NS_INLINE_DECL_THREADSAFE_REFCOUNTING(MetadataHolder) MediaInfo mInfo;};
struct DemuxerProxy {
 struct Data {bool mInitDone=false,mShouldComputeStartTime=true;};
 UniquePtr<Data> mData=MakeUnique<Data>();
 SHOULD_COMPUTE
};
struct MediaFormatReader {
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(MediaFormatReader)
 using MetadataPromise=MozPromise<RefPtr<MetadataHolder>,int,true>;
 using MediaDataPromise=MozPromise<RefPtr<MediaData>,int,true>;
 RefPtr<AbstractThread> thread;DemuxerProxy demuxer;DemuxerProxy* mDemuxer=&demuxer;
 MozPromiseHolder<MetadataPromise> pending;RefPtr<MetadataHolder> metadata=new MetadataHolder;
 int64_t dispatchedStart=-1;
 explicit MediaFormatReader(AbstractThread* q):thread(q){}
 AbstractThread* OwnerThread(){return thread;}
 RefPtr<MetadataPromise> AsyncReadMetadata(){if(demuxer.mData->mInitDone)return MetadataPromise::CreateAndResolve(metadata,"metadata already initialized");return pending.Ensure("metadata");}
 void Finish(bool compute){demuxer.mData->mShouldComputeStartTime=compute;demuxer.mData->mInitDone=true;pending.ResolveIfExists(metadata,"demuxer initialized");}
 bool ForceZeroStartTime() const;
 void DispatchSetStartTime(int64_t t){dispatchedStart=t;}
};
using MediaDecoderReader=MediaFormatReader;
FORCE_ZERO
using HaveStartTimePromise=MozPromise<bool,bool,false>;
RENDEZVOUS
class MediaDecoderReaderWrapper {
public:
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(MediaDecoderReaderWrapper)
 using MetadataPromise=MediaDecoderReader::MetadataPromise;
 MediaDecoderReaderWrapper(AbstractThread*,MediaDecoderReader*);
 RefPtr<MetadataPromise> ReadMetadata();void OnMetadataRead(MetadataHolder*);void OnMetadataNotRead(){}
 int64_t StartTimeMicroseconds(){return mStartTimeRendezvous->StartTime();}
 struct Time {int64_t t;int64_t ToMicroseconds()const{return t;}};
 Time StartTime(){return {mStartTimeRendezvous->StartTime()};}
 OLD_FIELD
 const RefPtr<AbstractThread> mOwnerThread;
 const RefPtr<MediaDecoderReader> mReader;
 bool mShutdown=false;RefPtr<StartTimeRendezvous> mStartTimeRendezvous;
};
CONSTRUCTOR
READ_METADATA
ON_METADATA
static void check(bool v,const char* message){if(!v){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}}
static void scenario(bool compute,bool reject,bool shutdown){
 RefPtr<AbstractThread> readerQueue=new AbstractThread,ownerQueue=new AbstractThread;
 RefPtr<MediaFormatReader> reader=new MediaFormatReader(readerQueue);
 RefPtr<MediaDecoderReaderWrapper> wrapper=new MediaDecoderReaderWrapper(ownerQueue,reader);
 check(!reader->demuxer.mData->mInitDone,"wrapper constructs before demux init");
 bool resolved=false,rejected=false;
 wrapper->ReadMetadata()->Then(ownerQueue,"consumer",[&](MetadataHolder*){resolved=true;},[&](int){rejected=true;});
 readerQueue->Run();ownerQueue->Run();
 check(!resolved&&!rejected&&!wrapper->mStartTimeRendezvous,"pending metadata cannot create start-time rendezvous");
 if(shutdown)wrapper->mShutdown=true;
 if(reject)reader->pending.Reject(9,"metadata failed");else reader->Finish(compute);
 readerQueue->Run();ownerQueue->Run();
 check(rejected==reject&&resolved==!reject,"metadata promise preserves success/error");
 if(shutdown||reject){check(!wrapper->mStartTimeRendezvous,"shutdown/error creates no rendezvous");return;}
 check(!!wrapper->mStartTimeRendezvous,"metadata creates rendezvous after demux initialization");
 if(compute){
  check(!wrapper->mStartTimeRendezvous->HaveStartTime(),"ordinary stream awaits first audio/video samples");
  RefPtr<MediaData> audio=new MediaData;audio->mTime=3000;
  wrapper->mStartTimeRendezvous->ProcessFirstSample<MediaData::AUDIO_DATA>(audio);
  check(!wrapper->mStartTimeRendezvous->HaveStartTime(),"one first sample still awaits the other track");
  RefPtr<MediaData> video=new MediaData;video->mTime=5000;
  wrapper->mStartTimeRendezvous->ProcessFirstSample<MediaData::VIDEO_DATA>(video);ownerQueue->Run();
  check(wrapper->StartTimeMicroseconds()==3000&&reader->dispatchedStart==3000,"ordinary stream keeps nonzero sample-based start time");
 }else{
  check(wrapper->mStartTimeRendezvous->HaveStartTime()&&reader->dispatchedStart==0,"MSE policy immediately establishes zero start time");
 }
 auto rendezvous=wrapper->mStartTimeRendezvous;
 wrapper->ReadMetadata();readerQueue->Run();ownerQueue->Run();
 check(wrapper->mStartTimeRendezvous==rendezvous,"dormant metadata preserves existing rendezvous");
 wrapper->mStartTimeRendezvous->Destroy();ownerQueue->Run();
}
int main(){scenario(true,false,false);scenario(false,false,false);scenario(true,true,false);scenario(true,false,true);std::puts("PASS: actual wrapper defers policy until demux init; nonzero/zero/dormant/error/shutdown preserved");}
'''.replace('SHOULD_COMPUTE', should).replace('FORCE_ZERO', force).replace('RENDEZVOUS', rendezvous).replace('OLD_FIELD', fields).replace('CONSTRUCTOR', constructor).replace('READ_METADATA', read).replace('ON_METADATA', metadata)
    helper = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_invokeasync.py'))
    helper['run_probe']((ROOT / 'xpcom/threads/MozPromise.h').read_text(), code)


if __name__ == '__main__':
    main()
