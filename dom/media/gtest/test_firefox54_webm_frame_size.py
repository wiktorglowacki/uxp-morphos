#!/usr/bin/env python3
"""Exercise actual VP8 parsing and the retained WebM size-cache update block.

The real libvpx peek function, public stream-info wrapper and VPXDecoder
helpers run unchanged. Only the decoder interface dispatch and Mozilla data
containers are adapted. This does not claim native demux/decode coverage.
"""
import argparse
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--cxx', default='c++')
    args = parser.parse_args()
    source = (args.source or ROOT / 'dom/media/webm/WebMDemuxer.cpp').read_text()
    vpx = (ROOT / 'dom/media/platforms/agnostic/VPXDecoder.cpp').read_text()
    framing = (ROOT / 'media/libvpx/libvpx/vp8/vp8_dx_iface.c').read_text()
    api = (ROOT / 'media/libvpx/libvpx/vpx/src/vpx_decoder.c').read_text()
    extract = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))['function']
    peek = extract(framing, 'static vpx_codec_err_t vp8_peek_si_internal(', inline=True)
    wrapper = extract(api, 'vpx_codec_err_t vpx_codec_peek_stream_info(', inline=True)
    helpers = extract(vpx, 'VPXDecoder::IsKeyframe(') + extract(vpx, 'VPXDecoder::GetFrameSize(')
    start = source.index('        if (isKeyframe) {', source.index('WebMDemuxer::GetNextPacket('))
    update = extract(source[start:], 'if (isKeyframe)', inline=True)
    code = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "vpx/vpx_decoder.h"
#include "vpx/vp8dx.h"
#include "vpx/internal/vpx_codec_internal.h"
#include "nestegg.h"
#define VPXMIN(a,b) ((a)<(b)?(a):(b))
static void check(bool value, const char* message) {
  if (!value) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
PEEK
static vpx_codec_err_t peek(const uint8_t* data, unsigned size, vpx_codec_stream_info_t* info) {
  return vp8_peek_si_internal(data, size, info, nullptr, nullptr);
}
static vpx_codec_iface vp8Interface = {};
vpx_codec_iface_t* vpx_codec_vp8_dx() { vp8Interface.dec.peek_si = peek; return &vp8Interface; }
vpx_codec_iface_t* vpx_codec_vp9_dx() { std::abort(); }
WRAPPER
template<typename T> struct Span {
  const T* data; size_t length;
  const T* Elements() const { return data; }
  size_t Length() const { return length; }
};
template<typename T> void PodZero(T* value) { std::memset(value, 0, sizeof(T)); }
struct nsIntSize {
  int width, height;
  nsIntSize(int w=0, int h=0) : width(w), height(h) {}
  bool operator==(const nsIntSize& other) const { return width==other.width && height==other.height; }
  bool operator!=(const nsIntSize& other) const { return !(*this==other); }
};
class VPXDecoder {
public:
  enum class Codec { VP8, VP9 };
  static bool IsKeyframe(Span<const uint8_t>, Codec);
  static nsIntSize GetFrameSize(Span<const uint8_t>, Codec);
};
HELPERS
struct MaybeSize {
  bool known = false; nsIntSize size;
  bool isSome() const { return known; }
  nsIntSize value() const { return size; }
};
static MaybeSize Some(nsIntSize size) { MaybeSize result; result.known=true; result.size=size; return result; }
struct VideoInfo { nsIntSize mDisplay = nsIntSize(640, 480); };
struct SharedTrackInfo {
  uint32_t id;
  SharedTrackInfo(const VideoInfo&, uint32_t value) : id(value) {}
};
struct TrackRef {
  SharedTrackInfo* ptr = nullptr;
  ~TrackRef() { delete ptr; }
  TrackRef& operator=(SharedTrackInfo* value) { delete ptr; ptr=value; return *this; }
  SharedTrackInfo* operator->() const { return ptr; }
};
static uint32_t sStreamSourceID = 0;
class Demuxer {
public:
  int mVideoCodec = NESTEGG_CODEC_VP8;
  MaybeSize mLastSeenFrameSize;
  struct { VideoInfo mVideo; } mInfo;
  TrackRef mSharedVideoTrackInfo;
  Demuxer() { mSharedVideoTrackInfo = new SharedTrackInfo(mInfo.mVideo, ++sStreamSourceID); }
  void Process(const std::vector<uint8_t>& bytes) {
    Span<const uint8_t> sample = {bytes.data(), bytes.size()};
    bool isKeyframe = VPXDecoder::IsKeyframe(sample, VPXDecoder::Codec::VP8);
    UPDATE
  }
};
static std::vector<uint8_t> frame(unsigned width, unsigned height) {
  return {0,0,0,0x9d,0x01,0x2a,uint8_t(width),uint8_t(width>>8),uint8_t(height),uint8_t(height>>8)};
}
int main() {
  std::vector<uint8_t> badSync(10);
  Span<const uint8_t> malformed = {badSync.data(), badSync.size()};
  vpx_codec_stream_info_t info = {}; info.sz=sizeof(info);
  check(vpx_codec_peek_stream_info(vpx_codec_vp8_dx(), badSync.data(), badSync.size(), &info)==VPX_CODEC_UNSUP_BITSTREAM,
        "actual parser rejects the malformed sync code");
  check(VPXDecoder::IsKeyframe(malformed, VPXDecoder::Codec::VP8),
        "actual retained helper reports keyframe before sync validation");
  check(VPXDecoder::GetFrameSize(malformed, VPXDecoder::Codec::VP8)==nsIntSize(0,0),
        "actual retained helper returns zero dimensions after parser rejection");
  Demuxer demux;
  auto valid=frame(640,480);
  demux.Process(valid);
  uint32_t original=demux.mSharedVideoTrackInfo->id;
  check(demux.mLastSeenFrameSize.value()==nsIntSize(640,480), "first valid size cached");
  demux.Process(badSync);
  check(demux.mLastSeenFrameSize.value()==nsIntSize(640,480), "malformed keyframe preserves valid cached size");
  demux.Process(valid);
  check(demux.mSharedVideoTrackInfo->id==original, "same size after malformed frame keeps stream identity");
  demux.Process(frame(0,480));
  check(demux.mLastSeenFrameSize.value()==nsIntSize(640,480), "zero-width keyframe preserves valid cached size");
  demux.Process(frame(640,0));
  check(demux.mLastSeenFrameSize.value()==nsIntSize(640,480), "zero-height keyframe preserves valid cached size");
  demux.Process(frame(320,240));
  check(demux.mLastSeenFrameSize.value()==nsIntSize(320,240), "genuine resolution change updates cache");
  check(demux.mInfo.mVideo.mDisplay==nsIntSize(320,240), "genuine resolution change updates display");
  check(demux.mSharedVideoTrackInfo->id==original+1, "genuine resolution change updates identity once");
  auto inter=frame(1280,720); inter[0]=1;
  demux.Process(inter);
  check(demux.mLastSeenFrameSize.value()==nsIntSize(320,240), "interframe cannot change cached size");
  check(demux.mSharedVideoTrackInfo->id==original+1, "interframe preserves identity");
  std::puts("PASS: actual VP8 parser/helper reaches invalid-size cache path; malformed/zero/interframe inputs preserve valid size and identity, genuine resolution changes still propagate");
}
'''
    for name, value in [('PEEK', peek), ('WRAPPER', wrapper), ('HELPERS', helpers), ('UPDATE', update)]:
        code = code.replace(name, value)
    with tempfile.TemporaryDirectory(prefix='bluefox54-webm-size-') as directory:
        work = Path(directory); (work / 'probe.cpp').write_text(code)
        subprocess.run([args.cxx, '-std=c++11', '-O2', '-I' + str(ROOT / 'media/libvpx/libvpx'),
                        '-I' + str(ROOT / 'media/libvpx/config/generic'),
                        '-I' + str(ROOT / 'media/libnestegg/include'), str(work / 'probe.cpp'), '-o', str(work / 'probe')], check=True)
        subprocess.run([str(work / 'probe')], check=True, timeout=15)


if __name__ == '__main__':
    main()
