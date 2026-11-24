#!/usr/bin/env python3
"""Compile the actual MorphOS high-fps code against narrow doubles:
MorphOSAboveFps (skip-nonref threshold, no overflow), MorphOSOnlyNonRefSlices
(AVCC NAL scan behind the NullData of a fully skipped sample), and VideoSink's
UpdateRenderedVideoFrames / MaybeResolveEndPromise (show-late-frames: the kept
late frame is shown but counted dropped; pref off = upstream counts).
Source checks cover the NullData wiring and the MFR accounting it relies on."""
from pathlib import Path
import subprocess, tempfile
p = Path(__file__).resolve().parents[3]
dec = (p / 'dom/media/platforms/ffmpeg/FFmpegVideoDecoder.cpp').read_text()
sink = (p / 'dom/media/mediasink/VideoSink.cpp').read_text()
sinkh = (p / 'dom/media/mediasink/VideoSink.h').read_text()
mfr = (p / 'dom/media/MediaFormatReader.cpp').read_text()
def body(s, signature):
    a = s.index(signature); b = s.index('\n}', a) + 2; return s[a:b]
above = body(dec, 'static bool\nMorphOSAboveFps(')
scan = body(dec, 'static bool\nMorphOSOnlyNonRefSlices(')
update = body(sink, 'void\nVideoSink::UpdateRenderedVideoFrames()')
resolve = body(sink, 'void\nVideoSink::MaybeResolveEndPromise()')
a = sinkh.index('  bool IsLateKept('); latekept = sinkh[a:sinkh.index('\n  }', a) + 4]
loopfilter = body(dec, 'void\nFFmpegVideoDecoder<LIBAV_VER>::InitCodecContext()')

# Wiring that the compiled pieces depend on.
outer = body(dec, 'MediaResult\nFFmpegVideoDecoder<LIBAV_VER>::DoDecode(MediaRawData* aSample, bool* aGotFrame,')
assert 'MorphOSAboveFps(aSample->mDuration' in outer
assert '((*mExtraData)[4] & 3) + 1' in outer and '(*mExtraData)[0] == 1' in outer
assert 'skip && mExtraData' in outer and 'new NullData(aSample->mOffset, aSample->mTime' in outer
assert 'skip_frame' not in body(dec, 'MediaResult\nFFmpegVideoDecoder<LIBAV_VER>::DoDecode(MediaRawData* aSample,\n')
assert 'std::min(mInfo.mImage.width, mInfo.mImage.height) > aboveHeight' in loopfilter
# MFR: every decoder output counts (NotifyNewOutput), a NullData is dropped
# with its queue slot, and only Flush resets the counts.
notify = body(mfr, 'void\nMediaFormatReader::NotifyNewOutput(')
assert 'decoder.mOutput.AppendElement(sample);\n    decoder.mNumSamplesOutput++;' in notify
assert ("decoder.mOutput[0]->mType == MediaData::NULL_DATA) {\n"
        in mfr and 'Dropping null data' in mfr)
a = mfr.index('Dropping null data'); assert 'decoder.mSizeOfQueue -= 1;' in mfr[a:a + 200]

code = r'''
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <climits>
#include <algorithm>
#include <memory>
#include <vector>
#include <deque>
#define MOZ_ASSERT(...) do {} while (0)
#define NS_ASSERTION(...) do {} while (0)
#define VSINK_LOG_V(...) do {} while (0)
static const int64_t MIN_UPDATE_INTERVAL_US = 1000000 / (60 * 2);
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
''' + above + scan + r'''
template <class T> struct RefPtr {
  T* p = nullptr;
  RefPtr() {}
  RefPtr(T* a) : p(a) {}
  T* operator->() const { return p; }
  explicit operator bool() const { return p; }
  operator T*() const { return p; }
};
template <class T> struct nsTArray {
  std::vector<T> v;
  size_t Length() const { return v.size(); }
  T& operator[](size_t i) { return v[i]; }
};
struct VideoData;
struct MediaData {
  int64_t mTime = 0, mDuration = 0;
  int64_t GetEndTime() const { return mTime + mDuration; }
  template <class T> T* As() { return static_cast<T*>(this); }
  virtual ~MediaData() {}
};
struct VideoData : MediaData { bool mSentToCompositor = false; int32_t mFrameID = 0; };
struct Queue {
  std::deque<MediaData*> q; bool finished = false;
  uint32_t GetSize() const { return q.size(); }
  RefPtr<MediaData> PeekFront() const { return q.empty() ? nullptr : q.front(); }
  RefPtr<MediaData> PopFront() { MediaData* f = q.front(); q.pop_front(); return f; }
  bool IsFinished() const { return finished; }
  void GetFirstElements(uint32_t n, nsTArray<RefPtr<MediaData>>* out) {
    for (uint32_t i = 0; i < n && i < q.size(); i++) out->v.push_back(q[i]);
  }
};
struct TimeDuration { double us; static TimeDuration FromMicroseconds(double u) { return {u}; } };
struct TimeStamp { double us = 0; TimeStamp operator+(TimeDuration d) const { return {us + d.us}; } };
struct Params { double mPlaybackRate = 1; };
struct AudioSink {
  int64_t pos = 0; Params params;
  bool IsPlaying() const { return true; }
  int64_t GetPosition(TimeStamp* t) { t->us = pos; return pos; }
  const Params& GetPlaybackParams() const { return params; }
};
struct FrameStatisticsData { uint64_t mParsedFrames, mDecodedFrames, mDroppedFrames; };
struct Stats {
  uint64_t presented = 0, dropped = 0;
  void NotifyPresentedFrame() { presented++; }
  void NotifyDecodedFrames(const FrameStatisticsData& d) { dropped += d.mDroppedFrames; }
};
struct Scheduler { template <class A, class B> void Ensure(TimeStamp, A, B) {} };
struct Request { bool Exists() const { return false; } };
struct Holder { int resolved = 0; void ResolveIfExists(bool, const char*) { resolved++; } };

struct VideoSink {
  AudioSink sinkObj; AudioSink* mAudioSink = &sinkObj;
  Queue queue; Queue& VideoQueue() { return queue; }
  Stats mFrameStats;
  int64_t mVideoFrameEndTime = -1;
  uint32_t mVideoQueueSendToCompositorSize = 3;
  Scheduler mUpdateScheduler; Request mVideoSinkEndRequest; Holder mEndPromiseHolder;
  uint32_t mMinVideoQueueSize;
  int32_t mLateKeptFrameID = 0;
  std::vector<int32_t> shown;   // frame IDs handed to the compositor, in order
  explicit VideoSink(uint32_t aMin) : mMinVideoQueueSize(aMin) {}
  void AssertOwnerThread() {}
  void UpdateRenderedVideoFramesByTimer() {}
  void RenderVideoFrames(uint32_t aMax, int64_t, const TimeStamp&) {
    for (uint32_t i = 0; i < aMax && i < queue.q.size(); i++) {
      auto* v = queue.q[i]->As<VideoData>();
      if (!v->mSentToCompositor) shown.push_back(v->mFrameID);
      v->mSentToCompositor = true;
    }
  }
''' + latekept + r'''
  void UpdateRenderedVideoFrames();
  void MaybeResolveEndPromise();
};
''' + update + resolve + r'''
static std::vector<std::unique_ptr<VideoData>> pool;
static int32_t nextID = 0;
static void Push(VideoSink& s, int64_t t, int64_t d) {
  pool.emplace_back(new VideoData);
  VideoData* v = pool.back().get();
  v->mTime = t; v->mDuration = d; v->mFrameID = ++nextID;
  s.queue.q.push_back(v);
}

int main() {
  // L2: same threshold as d * (max + 1) < 1000000, and no overflow.
  for (int32_t m = 1; m <= 240; m++) {
    for (int64_t d = 1; d <= 1100000; d += (d < 40000 ? 1 : 997)) {
      CHECK(MorphOSAboveFps(d, m) == (d * (int64_t(m) + 1) < 1000000));
    }
  }
  CHECK(!MorphOSAboveFps(33333, 30) && !MorphOSAboveFps(33334, 30) && !MorphOSAboveFps(33367, 30));
  CHECK(MorphOSAboveFps(16667, 30) && MorphOSAboveFps(16683, 30) && MorphOSAboveFps(20000, 30));
  CHECK(MorphOSAboveFps(32258, 30) && !MorphOSAboveFps(32259, 30));
  CHECK(!MorphOSAboveFps(INT64_MAX, 30) && !MorphOSAboveFps(INT64_MAX / 3, 30) &&
        !MorphOSAboveFps(INT64_MAX, INT32_MAX) && !MorphOSAboveFps(300000000000000000LL, 30));
  CHECK(!MorphOSAboveFps(16667, 0) && !MorphOSAboveFps(16667, -5) && !MorphOSAboveFps(0, 30) &&
        !MorphOSAboveFps(-16667, 30));
  CHECK(MorphOSAboveFps(1, INT32_MAX - 1) == false);

  // M1: NAL scan. Header byte: forbidden(1) nal_ref_idc(2) type(5).
  {
    const uint8_t b4[] = {0,0,0,3, 0x01,0xAA,0xBB};            // non-ref slice
    CHECK(MorphOSOnlyNonRefSlices(b4, sizeof b4, 4));
    const uint8_t p4[] = {0,0,0,2, 0x41,0x9A};                 // ref P slice
    CHECK(!MorphOSOnlyNonRefSlices(p4, sizeof p4, 4));
    const uint8_t idr[] = {0,0,0,2, 0x65,0x88};                // IDR
    CHECK(!MorphOSOnlyNonRefSlices(idr, sizeof idr, 4));
    const uint8_t idr2[] = {0,0,0,2, 0x01,0x9E, 0,0,0,2, 0x65,0x88};  // non-ref + IDR
    CHECK(!MorphOSOnlyNonRefSlices(idr2, sizeof idr2, 4));
    const uint8_t sei[] = {0,0,0,2, 0x06,0x05, 0,0,0,2, 0x01,0x9E};  // SEI + non-ref
    CHECK(MorphOSOnlyNonRefSlices(sei, sizeof sei, 4));
    const uint8_t two[] = {0,0,0,2, 0x01,0x9E, 0,0,0,2, 0x21,0x9E};  // non-ref + ref
    CHECK(!MorphOSOnlyNonRefSlices(two, sizeof two, 4));
    const uint8_t two0[] = {0,0,0,2, 0x01,0x9E, 0,0,0,2, 0x01,0x9F};
    CHECK(MorphOSOnlyNonRefSlices(two0, sizeof two0, 4));
    const uint8_t noslice[] = {0,0,0,2, 0x09,0x10, 0,0,0,2, 0x06,0x05};  // AUD + SEI
    CHECK(!MorphOSOnlyNonRefSlices(noslice, sizeof noslice, 4));
    const uint8_t sps[] = {0,0,0,2, 0x67,0x4d, 0,0,0,2, 0x01,0x9E};      // SPS(ref) + non-ref slice
    CHECK(MorphOSOnlyNonRefSlices(sps, sizeof sps, 4));
    const uint8_t trunc[] = {0,0,0,9, 0x01,0x9E};
    CHECK(!MorphOSOnlyNonRefSlices(trunc, sizeof trunc, 4));
    const uint8_t shortlen[] = {0,0,0,2, 0x01,0x9E, 0,0};
    CHECK(!MorphOSOnlyNonRefSlices(shortlen, sizeof shortlen, 4));
    const uint8_t zero[] = {0,0,0,0, 0,0,0,2, 0x01,0x9E};
    CHECK(!MorphOSOnlyNonRefSlices(zero, sizeof zero, 4));
    CHECK(!MorphOSOnlyNonRefSlices(b4, 0, 4));
    const uint8_t b2[] = {0,3, 0x01,0xAA,0xBB, 0,2, 0x01,0x9E};          // 2-byte lengths
    CHECK(MorphOSOnlyNonRefSlices(b2, sizeof b2, 2));
    CHECK(!MorphOSOnlyNonRefSlices(b4, sizeof b4, 2));  // wrong size: misparsed -> false
    const uint8_t b1[] = {2, 0x41,0x9A};
    CHECK(!MorphOSOnlyNonRefSlices(b1, sizeof b1, 1));
  }

  // M2: decoder slower than real time; every frame arrives already late.
  for (uint32_t min : {0u, 1u}) {
    VideoSink s(min);
    for (int i = 0; i < 30; i++) {
      s.sinkObj.pos = 100000 + i * 40000;                  // clock runs ahead
      Push(s, i * 16667, 16667);
      s.UpdateRenderedVideoFrames();
    }
    if (min) {
      CHECK(s.queue.GetSize() == 1);                       // newest kept
      CHECK(s.shown.size() == 30);                         // and each one shown
      CHECK(s.mFrameStats.presented == 0 && s.mFrameStats.dropped == 29);
      s.queue.finished = true;                             // end: kept one goes
      s.MaybeResolveEndPromise();
      CHECK(s.mFrameStats.presented == 0 && s.mFrameStats.dropped == 30);
    } else {
      CHECK(s.queue.GetSize() == 0 && s.shown.empty());    // upstream: none shown
      CHECK(s.mFrameStats.presented == 0 && s.mFrameStats.dropped == 30);
    }
  }
  // On time: sent before its end; kept past it as the only frame -> presented.
  for (uint32_t min : {0u, 1u}) {
    VideoSink s(min);
    Push(s, 0, 33333); Push(s, 33333, 33333);
    s.sinkObj.pos = 1000; s.UpdateRenderedVideoFrames();   // both sent on time
    s.sinkObj.pos = 70000; s.UpdateRenderedVideoFrames();  // both past their end
    CHECK(s.queue.GetSize() == min);
    CHECK(s.mFrameStats.dropped == 0);
    CHECK(s.mFrameStats.presented == 2 - min);
    Push(s, 66666, 33333); s.sinkObj.pos = 70000; s.UpdateRenderedVideoFrames();
    CHECK(s.mFrameStats.presented == 2 && s.mFrameStats.dropped == 0);
    CHECK(s.mLateKeptFrameID == 0);
  }
  // Mixed: a late burst after on-time play; queue of several late frames.
  {
    VideoSink s(1);
    Push(s, 0, 33333); s.sinkObj.pos = 0; s.UpdateRenderedVideoFrames();
    for (int i = 1; i <= 4; i++) Push(s, i * 33333, 33333);
    s.sinkObj.pos = 400000; s.UpdateRenderedVideoFrames();  // all late
    CHECK(s.queue.GetSize() == 1);
    CHECK(s.mFrameStats.presented == 1 && s.mFrameStats.dropped == 3);
    Push(s, 400000, 33333); s.UpdateRenderedVideoFrames();  // on time again
    CHECK(s.mFrameStats.presented == 1 && s.mFrameStats.dropped == 4);
    CHECK(s.queue.GetSize() == 1);
    s.sinkObj.pos = 440000; Push(s, 433333, 33333); s.UpdateRenderedVideoFrames();
    CHECK(s.mFrameStats.presented == 2 && s.mFrameStats.dropped == 4);
  }
  printf("PASS morphos high-fps: skip-nonref threshold (no overflow), AVCC non-ref scan, late-kept frame shown and counted dropped, pref off = upstream counts\n");
  return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / 'probe.cpp'; src.write_text(code)
    subprocess.run(['c++', '-std=c++14', '-Wall', '-Werror', '-Wno-unused-function', str(src),
                    '-o', str(Path(d) / 'probe')], check=True)
    subprocess.run([str(Path(d) / 'probe')], check=True)

# --- MediaFormatReader: late skip target (show-late-frames) and R1 (a NullData
# never ends an internal seek). ---
lateskip = body(mfr, 'static bool\nMorphOSLateSkipTarget(')
req = body(mfr, 'RefPtr<MediaDecoderReader::MediaDataPromise>\nMediaFormatReader::RequestVideoData(')
assert 'MediaPrefs::MorphOSShowLateFrames()' in req and '&mVideo.mMorphOSLastSkipTarget, &us)' in req
# L4: the guard lives with the video DecoderData and every demuxer reset
# (user seek, internal seek, ResetDecode, shutdown) clears it.
mfrh = (p / 'dom/media/MediaFormatReader.h').read_text()
a = mfrh.index('    void ResetDemuxer()\n'); resetdemuxer = mfrh[a:mfrh.index('\n    }\n', a) + 7]
assert 'mMorphOSLastSkipTarget = INT64_MIN;' in resetdemuxer
assert 'int64_t mMorphOSLastSkipTarget = INT64_MIN;' in mfrh
assert 'decoder.ResetDemuxer();' in body(mfr, 'void\nMediaFormatReader::InternalSeek(')
a = mfr.index('  if (mPendingSeekTime.isNothing()) {\n    return;\n  }\n\n  if (HasVideo()) {\n    mVideo.ResetDemuxer();')
assert a > 0
assert req.index('ShouldSkip(aSkipToNextKeyframe, timeThreshold)') < req.index('MorphOSLateSkipTarget(') < req.index('SkipVideoDemuxToNextKeyFrame(target)')
a = mfr.index('  // Drop any frames found prior our internal seek target.\n')
b = mfr.index('    decoder.mSizeOfQueue -= 1;\n  }\n', mfr.index('Dropping null data', a)) + len('    decoder.mSizeOfQueue -= 1;\n  }\n')
seekloop = mfr[a:b]
code2 = r'''
#define XP_MORPHOS 1
#include <cstdint>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>
#define LOGV(...) do {} while (0)
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
''' + lateskip + r'''
namespace media {
struct TimeUnit {
  int64_t us;
  static TimeUnit FromMicroseconds(int64_t u) { return {u}; }
  double ToSeconds() const { return us / 1e6; }
  bool operator>=(const TimeUnit& o) const { return us >= o.us; }
  bool operator<(const TimeUnit& o) const { return us < o.us; }
};
}
struct InternalSeekTarget {
  int64_t start, end; bool mDropTarget;
  media::TimeUnit Time() const { return {start}; }
  bool Contains(const media::TimeUnit& t) const { return t.us >= start && t.us < end; }
};
template <class T> struct Maybe {
  bool has = false; T v;
  explicit operator bool() const { return has; }
  T& ref() { return v; }
  void reset() { has = false; }
};
struct MediaData { enum Type { VIDEO_DATA, NULL_DATA }; Type mType; int64_t mTime; bool mKeyframe; };
template <class T> struct RefPtr {
  T* p; RefPtr(T* a) : p(a) {} T* operator->() const { return p; }
};
template <class T> struct nsTArray {
  std::vector<T> v;
  size_t Length() const { return v.size(); }
  T& operator[](size_t i) { return v[i]; }
  void RemoveElementAt(size_t i) { v.erase(v.begin() + i); }
};
struct TrackDemuxer { int resets = 0; void Reset() { resets++; } };
struct Request { void DisconnectIfExists() {} };
struct Samples { void Clear() {} };
struct VideoData {
  Request mDemuxRequest, mSeekRequest; Samples mQueuedSamples;
  TrackDemuxer demuxer; TrackDemuxer* mTrackDemuxer = &demuxer;
  int64_t mMorphOSLastSkipTarget = INT64_MIN;
''' + resetdemuxer + r'''
};
struct Decoder {
  Maybe<InternalSeekTarget> mTimeThreshold;
  nsTArray<RefPtr<MediaData>> mOutput;
  uint32_t mSizeOfQueue = 0;
};
static const char* TrackTypeToStr(int) { return "video"; }
static const int64_t sNoPreviousDecodedKeyframe = INT64_MAX;
static int64_t mPreviousDecodedKeyframeTime_us = 0;
static void Update(Decoder& decoder, int aTrack) {
''' + seekloop + r'''
}
static std::vector<MediaData> pool(64);
static int used = 0;
static MediaData* Make(MediaData::Type t, double s) {
  MediaData* m = &pool[used++]; m->mType = t; m->mTime = int64_t(s * 1e6); m->mKeyframe = false; return m;
}

int main() {
  // R1: resume after an underrun, target [2,3) with drop-target; B3's
  // NullData(3) comes out before B2, which the reorder delay holds back.
  {
    Decoder d; d.mTimeThreshold.has = true; d.mTimeThreshold.v = {2000000, 3000000, true};
    d.mOutput.v.push_back(Make(MediaData::NULL_DATA, 3.0)); d.mSizeOfQueue = 1;
    Update(d, 1);
    CHECK(d.mTimeThreshold && d.mOutput.Length() == 0 && d.mSizeOfQueue == 0);
    d.mOutput.v.push_back(Make(MediaData::VIDEO_DATA, 2.0)); d.mSizeOfQueue = 1;
    Update(d, 1);       // B2 reaches the target: threshold ends, B2 (shown before) dropped
    CHECK(!d.mTimeThreshold && d.mOutput.Length() == 0 && d.mSizeOfQueue == 0);
    d.mOutput.v.push_back(Make(MediaData::VIDEO_DATA, 4.0)); d.mSizeOfQueue = 1;
    Update(d, 1);       // the next frame goes through
    CHECK(d.mOutput.Length() == 1 && d.mSizeOfQueue == 1);
    // NullData behind a real frame past the target: the frame ends the seek
    // and stays at the head for ReturnOutput; the NullData waits behind it.
    Decoder e; e.mTimeThreshold.has = true; e.mTimeThreshold.v = {2000000, 3000000, false};
    e.mOutput.v.push_back(Make(MediaData::VIDEO_DATA, 2.5));
    e.mOutput.v.push_back(Make(MediaData::NULL_DATA, 2.6)); e.mSizeOfQueue = 2;
    Update(e, 1);
    CHECK(!e.mTimeThreshold && e.mOutput.Length() == 2 && e.mSizeOfQueue == 2);
    CHECK(e.mOutput[0]->mType == MediaData::VIDEO_DATA);
    // Only NullData before the target: all dropped, the seek still pending.
    Decoder f; f.mTimeThreshold.has = true; f.mTimeThreshold.v = {2000000, 3000000, true};
    f.mOutput.v.push_back(Make(MediaData::NULL_DATA, 1.9));
    f.mOutput.v.push_back(Make(MediaData::NULL_DATA, 2.4)); f.mSizeOfQueue = 2;
    Update(f, 1);
    CHECK(f.mTimeThreshold && f.mOutput.Length() == 0 && f.mSizeOfQueue == 0);
  }

  // Late skip target, unit cases.
  {
    int64_t last = INT64_MIN, t = 0;
    CHECK(MorphOSLateSkipTarget(5000000, 7000000, &last, &t) && t == 5000000 && last == 5000000);
    CHECK(!MorphOSLateSkipTarget(5000000, 7100000, &last, &t));          // landed, not demuxed yet
    CHECK(MorphOSLateSkipTarget(10000000, 10500000, &last, &t) && t == 10000000);
    int64_t before = last;
    CHECK(MorphOSLateSkipTarget(15000000, 12000000, &last, &t) && t == 12000000 && last == before);
  }

  // L4: late skip to K = 100 s, then a seek back to 95 s (demuxer reset).
  // When playback passes K again with the decoder late, K is a fresh target.
  {
    VideoData v; int64_t t = 0;
    CHECK(MorphOSLateSkipTarget(100000000, 101000000, &v.mMorphOSLastSkipTarget, &t) && t == 100000000);
    CHECK(!MorphOSLateSkipTarget(100000000, 101500000, &v.mMorphOSLastSkipTarget, &t));  // landed
    v.ResetDemuxer();                                                                   // seek to 95 s
    CHECK(v.demuxer.resets == 1 && v.mMorphOSLastSkipTarget == INT64_MIN);
    CHECK(MorphOSLateSkipTarget(100000000, 102000000, &v.mMorphOSLastSkipTarget, &t) && t == 100000000);
  }

  // Simulation: GOP 5 s, playback 1 s per s, decoder 0.5 s of content per s.
  // ShouldSkip as in MFR: the next key frame in demux order is at or behind
  // the playback position. Late landing: the decoder never lands ahead of
  // playback, lags at most about one GOP, and every key frame is skipped to
  // at most once. Upstream landing (target = playback): lands ahead.
  for (int late = 0; late <= 1; late++) {
    const double G = 5.0, r = 0.5, dt = 0.05;
    double t = 0.5, d = 0.0, maxLag = 0, maxAhead = 0;
    int64_t last = INT64_MIN; int skips = 0;
    std::vector<int64_t> targets;
    for (int i = 0; i < 2400; i++, t += dt) {
      double K = std::ceil(d / G - 1e-9) * G;        // next key frame at/after demux position
      if (K <= t) {
        int64_t target = int64_t(t * 1e6); bool skip = true;
        if (late) skip = MorphOSLateSkipTarget(int64_t(K * 1e6), int64_t(t * 1e6), &last, &target);
        if (skip) {
          double tg = target / 1e6;
          d = std::ceil(tg / G - 1e-9) * G;          // first key frame at/after target
          skips++; targets.push_back(target);
          maxAhead = std::max(maxAhead, d - t);
          continue;                                    // the skip itself takes the step
        }
      }
      d += r * dt;
      maxLag = std::max(maxLag, t - d);
    }
    if (late) {
      CHECK(maxAhead <= 0.0);
      CHECK(maxLag < G + 0.2);
      for (size_t k = 1; k < targets.size(); k++) CHECK(targets[k] > targets[k - 1]);
      CHECK(skips > 5);
    } else {
      CHECK(maxAhead > 2.0);                           // upstream: lands seconds ahead
    }
  }
  printf("PASS morphos high-fps MFR: NullData never ends an internal seek (R1), late skips land on the late key frame, never ahead, once per key frame, seek back clears the guard (L4)\n");
  return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / 'probe2.cpp'; src.write_text(code2)
    subprocess.run(['c++', '-std=c++14', '-Wall', '-Werror', '-Wno-unused-function',
                    '-Wno-unused-variable', str(src), '-o', str(Path(d) / 'probe2')], check=True)
    subprocess.run([str(Path(d) / 'probe2')], check=True)
