#!/usr/bin/env python3
"""Check actual decoder shutdown/drain bodies with bounded codec adapters.

Run with --tree pointing to an isolated conversion tree before the atomic port.
The real MozPromise implementation and argument ownership run on a deterministic
host queue. Codec functions and allocation tokens are observable adapters; this
is separate from native codec/browser qualification.
"""
from pathlib import Path
import argparse
import runpy

ROOT = Path(__file__).resolve().parents[3]


def function(source, signature, inline=False):
    at = source.index(signature)
    start = (source.rfind('\n', 0, at) + 1 if inline else
             source.rfind('\n', 0, source.rfind('\n', 0, at)) + 1)
    brace = source.index('{', at)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + '\n'


def drain_probe(source):
    modern = '::ProcessDecode(MediaRawData* aSample)' in source
    method = function(source, 'FFmpegVideoDecoder<LIBAV_VER>::ProcessDrain()')
    parser = '' if modern else function(
        source, 'FFmpegVideoDecoder<LIBAV_VER>::DoDecode(MediaRawData* aSample, bool* aGotFrame)')
    code = r'''
using MediaResult=int;
#define NS_ERROR_DOM_MEDIA_END_OF_STREAM -2
#define NS_ERROR_DOM_MEDIA_DECODE_ERR -3
#define NS_SUCCEEDED(v) ((v)>=0)
#define NS_FAILED(v) ((v)<0)
struct MediaRawData {
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(MediaRawData)
 int64_t mTimecode=0,mTime=0,mOffset=0;
 size_t Size() const{return 0;}const uint8_t* Data()const{return nullptr;}
};
struct ParserLibrary { template<class... A> int av_parser_parse2(A...){std::abort();} };
struct Callback { void DrainComplete(){} };
template<int> class FFmpegVideoDecoder {};
template<> class FFmpegVideoDecoder<61> {
public:
 using DecodedData=nsTArray<int>;
 using DecodePromise=MozPromise<DecodedData,int,true>;
 DRAIN_DECL
 MediaResult DoDecode(MediaRawData*,uint8_t*,int,bool*,DecodedData& out){
   ++codecDrains;out.AppendElement(70);out.AppendElement(71);
   return NS_ERROR_DOM_MEDIA_END_OF_STREAM;
 }
 MediaResult DoDecode(MediaRawData*,uint8_t*,int,bool*){++codecDrains;return NS_ERROR_DOM_MEDIA_END_OF_STREAM;}
 MediaResult DoDecode(MediaRawData*,bool*);
 int codecDrains=0;bool mDrainComplete=false;int64_t mLastInputDts=0;
 void* mCodecContext=nullptr;int* mCodecParser=nullptr;ParserLibrary library;ParserLibrary* mLib=&library;
 Callback callback;Callback* mCallback=&callback;
};
PARSER_BODY
DRAIN_BODY
void checkDrain(){
 RefPtr<AbstractThread> queue=new AbstractThread;
 FFmpegVideoDecoder<61> decoder;
 FIRST_DRAIN
 check(decoder.codecDrains==1,"empty drain must reach codec and release delayed frames");
 MODERN_DRAIN_CHECKS
 std::puts("PASS: actual FFmpeg drain releases delayed frames and then resolves an empty batch");
}
'''
    declaration = 'RefPtr<DecodePromise> ProcessDrain();' if modern else 'void ProcessDrain();'
    first = ('int frames=-1;decoder.ProcessDrain()->Then(queue,"drain",'
             '[&](const FFmpegVideoDecoder<61>::DecodedData& out){frames=out.Length();},'
             '[](){std::abort();});queue->Run();' if modern else 'decoder.ProcessDrain();')
    checks = r'''
 check(frames==2,"all delayed frames must reach the resolved batch");
 decoder.ProcessDrain()->Then(queue,"drain again",
  [&](const FFmpegVideoDecoder<61>::DecodedData& out){frames=out.Length();},[](){std::abort();});
 queue->Run();check(frames==0 && decoder.codecDrains==1,"completed drain must resolve empty without resending input");
'''
    return (code.replace('DRAIN_DECL', declaration).replace('PARSER_BODY', parser)
            .replace('DRAIN_BODY', method).replace('FIRST_DRAIN', first)
            .replace('MODERN_DRAIN_CHECKS', checks if modern else ''))


def flush_probe(reader, buffer_source):
    code = r'''
struct TrackInfo {enum TrackType{kAudioTrack,kVideoTrack};};
struct MediaData {enum Type{AUDIO_DATA,VIDEO_DATA};};
class SharedShutdownPromiseHolder:public MozPromiseHolder<ShutdownPromise> {
public:NS_INLINE_DECL_THREADSAFE_REFCOUNTING(SharedShutdownPromiseHolder)
};
struct MediaDecoderReader {using BufferedUpdatePromise=MozPromise<bool,bool,true>;};
class ProbeDemuxer {
public:
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(ProbeDemuxer)
 using Promise=MozPromise<bool,MediaResult,true>;
 explicit ProbeDemuxer(AbstractThread* q):queue(q){}
 RefPtr<Promise> NotifyDataArrived(){
  RefPtr<ProbeDemuxer> self=this;
  return InvokeAsync(queue,"notify",[self](){++self->notifications;return Promise::CreateAndResolve(true,"refresh");});
 }
 RefPtr<AbstractThread> queue;int notifications=0;
};
class MediaFormatReader:public MediaDecoderReader {
public:
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(MediaFormatReader)
 using TrackType=TrackInfo::TrackType;
 using NotifyDataArrivedPromise=ProbeDemuxer::Promise;
 class DecoderData;
 struct Pool {
  nsTArray<RefPtr<ShutdownPromise>> promises;int complete=0;
  void Track(RefPtr<ShutdownPromise> p){
   promises.AppendElement(p);
   p->Then(AbstractThread::GetCurrent(),"pool",[this](){++complete;},[](){std::abort();});
  }
 } pool;
 Pool* mShutdownPromisePool=&pool;
 explicit MediaFormatReader(AbstractThread* q):queue(q),mDemuxer(new ProbeDemuxer(q)){}
 AbstractThread* OwnerThread(){return queue;}
 bool OnTaskQueue(){return true;}
 void ScheduleUpdate(TrackType){++updates;}
 void NotifyError(TrackType,MediaResult){++errors;}
 void UpdateBuffered(){buffered=true;}
 void NotifyTrackDemuxers(){}
 void NotifyDataArrived();
 RefPtr<BufferedUpdatePromise> UpdateBufferedWithPromise();
 RefPtr<AbstractThread> queue;int updates=0,errors=0;
 RefPtr<ProbeDemuxer> mDemuxer;
 MozPromiseRequestHolder<NotifyDataArrivedPromise> mNotifyDataArrivedPromise;
 bool mShutdown=false,mDemuxerInitDone=true,mPendingNotifyDataArrived=false,buffered=false;
};
BUFFER_NOTIFY
BUFFER_REFRESH
class MediaFormatReader::DecoderData {
public:
 explicit DecoderData(MediaFormatReader* o):mOwner(o),mMutex("data"){}
 ~DecoderData(){mOwner=nullptr;}
 void ShutdownDecoder();void Flush();bool CancelWaitingForKey(){return false;}
 enum class DrainState{None};
 MediaFormatReader* mOwner;Mutex mMutex;
 RefPtr<MediaDataDecoder> mDecoder;
 MozPromiseRequestHolder<MediaDataDecoder::DecodePromise> mDecodeRequest,mDrainRequest;
 DrainState mDrainState=DrainState::None;
 RefPtr<SharedShutdownPromiseHolder> mShutdownPromise;
 nsTArray<int> mOutput;
 bool mFlushing=false,mFlushed=false;
 int mNumSamplesInput=0,mNumSamplesOutput=0,mSizeOfQueue=0;
 MediaData::Type mType=MediaData::AUDIO_DATA;
 const char* mDescription="probe";
};
DATA_SHUTDOWN
DATA_FLUSH
class RejectFlushCodec:public FFmpegDataDecoder<61> {
public:
 using FFmpegDataDecoder<61>::FFmpegDataDecoder;
 RefPtr<FlushPromise> Flush()override{return FlushPromise::CreateAndReject(-1,"flush rejected");}
};
void checkFlushShutdown(bool rejected){
 RefPtr<AbstractThread> queue=new AbstractThread;AbstractThread::current=queue;
 Library lib;bool destroyed=false,stale=false;
 MediaFormatReader owner(queue);
 UniquePtr<MediaFormatReader::DecoderData> data(new MediaFormatReader::DecoderData(&owner));
 data->mDecoder=rejected?static_cast<MediaDataDecoder*>(new RejectFlushCodec(queue,&lib,destroyed)):
                        static_cast<MediaDataDecoder*>(new FFmpegDataDecoder<61>(queue,&lib,destroyed));
 RefPtr<MediaDataDecoder::DecodePromise::Private> pending=new MediaDataDecoder::DecodePromise::Private("decode");
 pending->Then(queue,"stale",[&](const MediaDataDecoder::DecodedData&){stale=true;},[&](int){stale=true;})->Track(data->mDecodeRequest);
 data->Flush();
 check(data->mFlushing && !data->mDecodeRequest.Exists(),"flush must disconnect pending decode");
 data->ShutdownDecoder();
 check(owner.pool.promises.Length()==1 && !lib.closed,"shutdown during flush must wait through its completion");
 data=nullptr; // Queued continuations must avoid accessing the retired state.
 pending->Resolve(MediaDataDecoder::DecodedData(),"late decode");
 queue->Run();
 check(!stale && destroyed && lib.closed,"late decode suppressed and decoder cleanup completed");
 check(owner.pool.complete==1 && !owner.errors,"flush resolve/reject both finish shutdown exactly once");
 check(lib.flushes==(rejected?0:1),"successful flush reaches codec before shutdown");
 AbstractThread::current=nullptr;
 std::puts(rejected?"PASS: rejected flush followed by shutdown":"PASS: pending decode/flush/shutdown and retired state lifetime");
}
void checkBufferedRefresh(){
 RefPtr<AbstractThread> queue=new AbstractThread;
 RefPtr<MediaFormatReader> reader=new MediaFormatReader(queue);
 bool completed=false,observed=false;
 reader->UpdateBufferedWithPromise()->Then(queue,"buffered",[&](){completed=true;observed=reader->buffered;},[](){std::abort();});
 check(!completed && !reader->buffered,"buffer update must wait for demuxer work");
 queue->Run();check(completed && observed,"buffered state must be published before promise resolution");
 reader=new MediaFormatReader(queue);completed=false;
 reader->UpdateBufferedWithPromise()->Then(queue,"cancel",[](){std::abort();},[&](){completed=true;});
 reader->mShutdown=true;queue->Run();
 check(completed && !reader->buffered,"shutdown during buffered refresh must reject without updating state");
 std::puts("PASS: buffered refresh waits for demuxer and rejects on shutdown");
}
'''
    return (code.replace('DATA_SHUTDOWN', function(reader, 'MediaFormatReader::DecoderData::ShutdownDecoder()'))
            .replace('DATA_FLUSH', function(reader, 'MediaFormatReader::DecoderData::Flush()'))
            .replace('BUFFER_NOTIFY', function(reader, 'MediaFormatReader::NotifyDataArrived()'))
            .replace('BUFFER_REFRESH', function(buffer_source, 'MediaFormatReader::UpdateBufferedWithPromise()')))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    parser.add_argument('--old-wrapper', type=Path)
    parser.add_argument('--old-drain', type=Path)
    parser.add_argument('--old-buffer', type=Path)
    parser.add_argument('--sanitize', action='store_true', help='require host ASan/UBSan runtimes')
    args = parser.parse_args()
    tree = args.tree.resolve()
    decoder = (tree / 'dom/media/platforms/ffmpeg/FFmpegDataDecoder.cpp').read_text()
    reader = (tree / 'dom/media/MediaFormatReader.cpp').read_text()
    wrapper_source = args.old_wrapper.read_text() if args.old_wrapper else reader
    wrapper = wrapper_source[wrapper_source.index('class MediaFormatReader::DecoderFactory::Wrapper'):]
    method = function(wrapper, 'Shutdown() override', inline=True).replace(' override', '')
    modern = method.lstrip().startswith('RefPtr')
    code = r'''
#include "production-MozPromise.h"
using namespace mozilla;
using ShutdownPromise = MozPromise<bool,bool,false>;
static void check(bool v,const char* m){if(!v){std::fprintf(stderr,"FAIL: %s\n",m);std::exit(1);}}
struct StaticMutex {};
struct StaticMutexAutoLock { explicit StaticMutexAutoLock(StaticMutex&) {} };
struct AVCodecContext { char* extradata = new char; };
struct AVFrame {};
struct Library {
 bool closed=false;int frees=0,frames=0,flushes=0;
 void avcodec_close(AVCodecContext*){closed=true;}
 template<class T> void av_freep(T** p){delete *p;*p=nullptr;++frees;}
 void av_frame_free(AVFrame** p){delete *p;*p=nullptr;++frames;}
 void avcodec_flush_buffers(AVCodecContext*){++flushes;}
};
class MediaDataDecoder {
public:
 using DecodedData=nsTArray<int>;
 using DecodePromise=MozPromise<DecodedData,int,true>;
 using FlushPromise=MozPromise<bool,int,true>;
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(MediaDataDecoder)
 virtual RefPtr<ShutdownPromise> Shutdown()=0;
 virtual RefPtr<FlushPromise> Flush()=0;
 virtual ~MediaDataDecoder()=default;
};
#define LIBAV_VER 61
template<int> class FFmpegDataDecoder {};
template<> class FFmpegDataDecoder<61>:public MediaDataDecoder {
public:
 FFmpegDataDecoder(AbstractThread* q,Library* l,bool& d):mTaskQueue(q),mLib(l),destroyed(d){}
 ~FFmpegDataDecoder(){destroyed=true;}
 RefPtr<ShutdownPromise> Shutdown() override;
 RefPtr<FlushPromise> Flush() override;
 RefPtr<FlushPromise> ProcessFlush();
 void ProcessShutdown();
 RefPtr<AbstractThread> mTaskQueue;
 Library* mLib;
 AVCodecContext* mCodecContext=new AVCodecContext;
 AVFrame* mFrame=new AVFrame;
 static StaticMutex sMonitor;
 bool& destroyed;
};
StaticMutex FFmpegDataDecoder<61>::sMonitor;
DECODER_SHUTDOWN
DECODER_CLEANUP
DECODER_FLUSH
CODEC_FLUSH
class Token {
public:
 NS_INLINE_DECL_THREADSAFE_REFCOUNTING(Token)
 explicit Token(bool& d):destroyed(d){} ~Token(){destroyed=true;}
 bool& destroyed;
};
class Wrapper {
public:
 Wrapper(already_AddRefed<MediaDataDecoder> d,already_AddRefed<Token> t):mDecoder(d),mToken(t){}
 WRAPPER_SHUTDOWN
 RefPtr<MediaDataDecoder> mDecoder;
 RefPtr<Token> mToken;
};
int main(){
 RefPtr<AbstractThread> queue=new AbstractThread;
 AbstractThread::current=queue;
 Library lib;
 bool decoderDestroyed=false,tokenDestroyed=false,complete=false;
 RefPtr<MediaDataDecoder> decoder=new FFmpegDataDecoder<61>(queue,&lib,decoderDestroyed);
 RefPtr<Token> token=new Token(tokenDestroyed);
 Wrapper wrapper(decoder.forget(),token.forget());
 START_SHUTDOWN
 check(!lib.closed,"codec cleanup must wait for queued work");
 check(!tokenDestroyed,"allocation token must remain held until codec shutdown completes");
 check(!complete,"shutdown completion must wait for actual cleanup");
 queue->Run();
 check(lib.closed && lib.frees==2 && lib.frames==1,"actual shutdown frees codec, extradata and frame once");
 check(decoderDestroyed,"last queued decoder reference releases after cleanup");
 check(tokenDestroyed && complete,"token release and returned completion follow codec cleanup");
 std::puts("PASS: actual FFmpeg cleanup, queued lifetime and allocation token completion");
 AbstractThread::current=nullptr;
}
'''
    start = ('auto p=wrapper.Shutdown();p->Then(queue,"done",[&](){complete=true;},[](){std::abort();});'
             if modern else 'wrapper.Shutdown();')
    code = code.replace('DECODER_SHUTDOWN', function(decoder, 'FFmpegDataDecoder<LIBAV_VER>::Shutdown()'))
    code = code.replace('DECODER_CLEANUP', function(decoder, 'FFmpegDataDecoder<LIBAV_VER>::ProcessShutdown()'))
    code = code.replace('DECODER_FLUSH', function(decoder, 'FFmpegDataDecoder<LIBAV_VER>::Flush()'))
    code = code.replace('CODEC_FLUSH', function(decoder, 'FFmpegDataDecoder<LIBAV_VER>::ProcessFlush()'))
    code = code.replace('WRAPPER_SHUTDOWN', method).replace('START_SHUTDOWN', start)
    video = (args.old_drain or tree / 'dom/media/platforms/ffmpeg/FFmpegVideoDecoder.cpp').read_text()
    code = code.replace('int main(){', 'void checkShutdown(){')
    buffer_source = args.old_buffer.read_text() if args.old_buffer else reader
    code += drain_probe(video) + flush_probe(reader, buffer_source)
    code += '\nint main(){checkShutdown();checkDrain();checkFlushShutdown(false);checkFlushShutdown(true);checkBufferedRefresh();}\n'
    helper = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_invokeasync.py'))
    helper['run_probe']((ROOT / 'xpcom/threads/MozPromise.h').read_text(), code,
                        ['-fsanitize=address,undefined', '-fno-omit-frame-pointer'] if args.sanitize else [])


if __name__ == '__main__':
    main()
