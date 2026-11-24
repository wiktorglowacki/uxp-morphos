#!/usr/bin/env python3
"""Run actual FFmpeg adapter init/shutdown with poisoned allocations and failures."""
from pathlib import Path
import subprocess
import tempfile

platform = Path(__file__).resolve().parents[4]
source_path = 'dom/media/platforms/ffmpeg/FFmpegDataDecoder.cpp'


def methods(source):
    init = source.index('nsresult\nFFmpegDataDecoder<LIBAV_VER>::InitDecoder()')
    shutdown = source.index('void\nFFmpegDataDecoder<LIBAV_VER>::ProcessShutdown()')
    return (source[init:source.index('\n}\n', init) + 3] +
            source[shutdown:source.index('\n}\n', shutdown) + 3])


PRELUDE = r'''
#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>
#define LIBAV_VER 60
#define AV_INPUT_BUFFER_PADDING_SIZE 64
#define NS_WARNING(...)
#define FFMPEG_LOG(...)
#define RESULT_DETAIL(s) s
using nsresult=int;
const int NS_OK=0, NS_ERROR_FAILURE=1, NS_ERROR_OUT_OF_MEMORY=2, NS_ERROR_DOM_MEDIA_FATAL_ERR=3;
static nsresult MediaResult(nsresult result,const char*) { return result; }
struct StaticMutex { bool locked=false; };
struct StaticMutexAutoLock {
  StaticMutex& mutex;
  explicit StaticMutexAutoLock(StaticMutex& m):mutex(m) { assert(!m.locked); m.locked=true; }
  ~StaticMutexAutoLock() { mutex.locked=false; }
};
struct AVCodec {};
struct AVFrame {};
struct AVCodecContext { void* opaque=nullptr; int extradata_size=0; uint8_t* extradata=nullptr; void* priv=nullptr; };
struct Buffer {
  size_t length;
  std::vector<uint8_t> bytes={1,2,0,4,255};
  explicit Buffer(size_t n):length(n){}
  size_t Length() const { return length; }
  const uint8_t* Elements() const { return bytes.data(); }
};
struct FFmpegLibWrapper {
  std::map<void*,size_t> live;
  bool codecFound=true,failContext=false,failExtra=false,failOpen=false,badPadding=false,badPayload=false;
  unsigned contexts=0,mallocs=0,opens=0,closes=0,framesFreed=0;
  size_t requested=0;
  AVCodec codec;
  void* allocate(size_t n) { void* p=malloc(n); assert(p); live[p]=n; memset(p,0xcd,n); return p; }
  void av_freep(void* address) {
    void* p=nullptr; memcpy(&p,address,sizeof(p));
    if(p) { assert(live.erase(p)==1); free(p); }
    p=nullptr; memcpy(address,&p,sizeof(p));
  }
  AVCodecContext* avcodec_alloc_context3(AVCodec*) {
    contexts++;
    if(failContext) return nullptr;
    auto* c=new(allocate(sizeof(AVCodecContext))) AVCodecContext;
    c->priv=allocate(8); return c;
  }
  void* av_malloc(size_t n) { mallocs++; requested=n; return failExtra ? nullptr : allocate(n); }
  void avcodec_close(AVCodecContext* c) {
    closes++;
    // A decoder close never owns user extradata. It may still inspect it.
    if(c->extradata) assert(live.count(c->extradata));
    av_freep(&c->priv);
  }
  int avcodec_open2(AVCodecContext* c,AVCodec*,void*) {
    opens++;
    if(c->extradata_size) {
      const uint8_t expected[]={1,2,0,4,255};
      badPayload=c->extradata_size!=5 || memcmp(c->extradata,expected,5);
      for(unsigned i=0;i<64;i++) if(c->extradata[c->extradata_size+i]) badPadding=true;
    }
    if(failOpen) { avcodec_close(c); return -1; }
    return 0;
  }
  void av_frame_free(AVFrame** frame) { if(*frame) { framesFreed++; av_freep(frame); } }
};
template<int> class FFmpegDataDecoder;
template<> class FFmpegDataDecoder<LIBAV_VER> {
public:
  explicit FFmpegDataDecoder(FFmpegLibWrapper* lib):mLib(lib){}
  FFmpegLibWrapper* mLib;
  AVCodecContext* mCodecContext=nullptr;
  AVFrame* mFrame=nullptr;
  std::unique_ptr<Buffer> mExtraData;
  int mCodecID=1;
  unsigned codecInits=0;
  static StaticMutex sMonitor;
  static AVCodec* FindAVCodec(FFmpegLibWrapper* l,int) { return l->codecFound ? &l->codec : nullptr; }
  void InitCodecContext() { codecInits++; }
  nsresult InitDecoder();
  void ProcessShutdown();
};
StaticMutex FFmpegDataDecoder<LIBAV_VER>::sMonitor;
'''

MAIN = r'''
static unsigned checks;
#define CHECK(value,label) do { checks++; if(!(value)) { std::cerr << "FAIL " << label << '\n'; return 1; } } while(0)
int main(int argc,char** argv) {
  std::string scenario=argc>1 ? argv[1] : "all";
  if(scenario=="all" || scenario=="padding") {
    FFmpegLibWrapper lib; FFmpegDataDecoder<60> d(&lib); d.mExtraData.reset(new Buffer(5));
    CHECK(d.InitDecoder()==NS_OK,"successful init");
    CHECK(!lib.badPadding,"zero input padding");
    CHECK(!lib.badPayload,"unchanged payload");
    CHECK(d.codecInits==1 && lib.opens==1,"codec initialized/opened once");
    d.mFrame=(AVFrame*)lib.allocate(sizeof(AVFrame));
    d.ProcessShutdown(); CHECK(!d.mCodecContext && !d.mFrame && lib.live.empty(),"normal cleanup");
    d.ProcessShutdown(); CHECK(lib.framesFreed==1 && lib.live.empty(),"idempotent shutdown");
  }
  if(scenario=="all" || scenario=="open-failure") {
    FFmpegLibWrapper lib; lib.failOpen=true;
    FFmpegDataDecoder<60> d(&lib); d.mExtraData.reset(new Buffer(5));
    CHECK(d.InitDecoder()!=NS_OK,"failed open is reported");
    CHECK(!d.mCodecContext && lib.live.empty(),"open failure frees user extradata and context");
    d.ProcessShutdown(); CHECK(lib.live.empty(),"failed init followed by caller shutdown");
  }
  if(scenario=="all" || scenario=="allocation-failure") {
    FFmpegLibWrapper lib; lib.failExtra=true;
    FFmpegDataDecoder<60> d(&lib); d.mExtraData.reset(new Buffer(5));
    CHECK(d.InitDecoder()==NS_ERROR_OUT_OF_MEMORY,"extradata OOM is reported");
    CHECK(!d.mCodecContext && lib.live.empty(),"allocation failure frees unopened context/private state");
    CHECK(!d.codecInits && !lib.opens,"no subclass resources before failed allocation");
    d.ProcessShutdown(); CHECK(lib.live.empty(),"OOM followed by caller shutdown");
  }
  if(scenario=="all" || scenario=="int-limit") {
    const size_t bad[]={size_t(INT_MAX)-63,size_t(INT_MAX),size_t(UINT32_MAX),SIZE_MAX};
    for(size_t n:bad) {
      FFmpegLibWrapper lib; lib.failExtra=true;
      FFmpegDataDecoder<60> d(&lib); d.mExtraData.reset(new Buffer(n));
      CHECK(d.InitDecoder()!=NS_OK,"oversized extradata fails");
      CHECK(!lib.contexts && !lib.mallocs && !d.codecInits,"oversize rejected before allocation/narrowing");
      d.ProcessShutdown(); CHECK(lib.live.empty(),"oversize retains no resources");
    }
  }
  if(scenario=="all") {
    for(int zero=0;zero<2;zero++) {
      FFmpegLibWrapper lib; FFmpegDataDecoder<60> d(&lib);
      if(zero) d.mExtraData.reset(new Buffer(0));
      CHECK(d.InitDecoder()==NS_OK,"absent/empty extradata init");
      CHECK(!d.mCodecContext->extradata && !d.mCodecContext->extradata_size && !lib.mallocs,"empty needs no padded allocation");
      d.ProcessShutdown(); CHECK(lib.live.empty(),"empty cleanup");
    }
    { FFmpegLibWrapper lib; lib.codecFound=false; FFmpegDataDecoder<60> d(&lib);
      CHECK(d.InitDecoder()==NS_ERROR_FAILURE && !lib.contexts,"unavailable codec"); }
    { FFmpegLibWrapper lib; lib.failContext=true; FFmpegDataDecoder<60> d(&lib);
      CHECK(d.InitDecoder()==NS_ERROR_FAILURE && !d.codecInits && lib.live.empty(),"context allocation failure"); }
    { FFmpegLibWrapper lib; lib.failExtra=true; FFmpegDataDecoder<60> d(&lib);
      d.mExtraData.reset(new Buffer(size_t(INT_MAX)-64));
      CHECK(d.InitDecoder()==NS_ERROR_OUT_OF_MEMORY,"largest accepted padded allocation may fail normally");
      CHECK(lib.requested==size_t(INT_MAX) && lib.live.empty(),"padding addition boundary is exact and cleaned"); }
    { FFmpegLibWrapper lib; lib.failOpen=true; FFmpegDataDecoder<60> d(&lib);
      CHECK(d.InitDecoder()!=NS_OK && !d.mCodecContext && lib.live.empty(),"open failure without extradata"); }
  }
  std::cout << "FFMPEG-INIT:PASS " << checks << " checks scenario=" << scenario << '\n';
}
'''


def build(text, path):
    cpp = path.with_suffix('.cpp')
    cpp.write_text(PRELUDE + methods(text) + MAIN)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror',
                    str(cpp), '-o', str(path)], check=True)


with tempfile.TemporaryDirectory(prefix='ffmpeg-init-host-') as temp:
    directory = Path(temp)
    fixed = directory / 'fixed'
    build((platform / source_path).read_text(), fixed)
    subprocess.run([str(fixed)], check=True)
    baseline = '665c5fc95ea0a4e2bf67dfb4c6533e51ddd91a70'
    old_source = subprocess.check_output(['git', 'show', baseline + ':' + source_path], cwd=platform, text=True)
    old = directory / 'old'
    build(old_source, old)
    for scenario, expected in [('padding', 'zero input padding'),
                               ('open-failure', 'open failure frees user extradata'),
                               ('allocation-failure', 'allocation failure frees unopened'),
                               ('int-limit', 'oversize rejected before allocation')]:
        result = subprocess.run([str(old), scenario], capture_output=True, text=True)
        if result.returncode == 0 or expected not in result.stderr:
            raise SystemExit('Original source did not fail ' + scenario + ': ' + result.stdout + result.stderr)
        print('FFMPEG-INIT-OLD: expected negative ' + scenario)
