#!/usr/bin/env python3
"""Exercise the actual packet-copy block without allocating years of audio.

The adapter replaces segment iteration and PCM storage; CheckedInt and the
production duration/clamp/error branches are unchanged. Not a codec runtime test.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "dom/media/encoder/OpusTrackEncoder.cpp"


def check(source):
    start = source.index("    // Start encoding data.")
    end = source.index("    RefPtr<EncodedFrame> audiodata", start)
    block = source[start:end]
    with tempfile.TemporaryDirectory(prefix="opus-duration-") as temp:
        temp = Path(temp)
        (temp / "mozilla").symlink_to(ROOT / "mfbt", target_is_directory=True)
        cpp = temp / "check.cpp"
        exe = temp / "check"
        cpp.write_text(CPP.replace("@BLOCK@", block))
        subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror",
                        "-I", str(temp), str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


CPP = r"""
#include <cassert>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <initializer_list>
#include <mozilla/CheckedInt.h>
#undef MOZ_ASSERT
#define MOZ_ASSERT(condition, ...) assert(condition)
#undef MOZ_ASSERT_UNREACHABLE
#define MOZ_ASSERT_UNREACHABLE(...) ((void)0)
#define NS_ERROR_FAILURE 1
using mozilla::CheckedInt;
using StreamTime = int64_t;
using AudioDataValue = float;
static int copied;
static size_t cleared;
static bool overrun;
void* CheckedMemset(void* p, int, size_t n) {
  cleared = n;
  overrun = n > 9600 * sizeof(AudioDataValue);
  return p;
}
#define memset CheckedMemset
struct AudioChunk {
  StreamTime duration;
  bool silence;
  StreamTime GetDuration() const { return duration; }
  bool IsNull() const { return silence; }
};
struct AudioSegment {
  AudioChunk chunk;
  struct ChunkIterator {
    AudioSegment& s;
    bool done = false;
    explicit ChunkIterator(AudioSegment& segment) : s(segment) {}
    bool IsEnded() const { return done; }
    AudioChunk operator*() const { return s.chunk; }
    void Next() { done = true; }
  };
};
template<typename T, size_t Capacity> struct AutoTArray {
  T data[Capacity];
  void SetLength(int) {}
  T* Elements() { return data; }
};
struct AudioTrackEncoder {
  static void InterleaveTrackData(AudioChunk&, int32_t n, uint32_t, AudioDataValue*) {
    copied = n;
  }
};
struct Encoder {
  AudioSegment mSourceSegment;
  int mChannels;
  int packet;
  int GetPacketDuration() { return packet; }
  int Run() {
    const int framesToFetch = packet;
@BLOCK@
    copied = frameCopied;
    return 0;
  }
};
int main() {
  for (StreamTime duration : {int64_t(0), int64_t(17), int64_t(960),
                             int64_t(INT_MAX), int64_t(INT_MAX) + 1,
                             (int64_t(1) << 32) + 17, INT64_MAX}) {
    for (bool silence : {false, true}) {
      Encoder encoder{{{duration, silence}}, 2, 960};
      copied = -1; cleared = 0; overrun = false;
      assert(encoder.Run() == 0);
      int expected = duration < 960 ? static_cast<int>(duration) : 960;
      assert(copied == expected);
      assert(!overrun);
      assert(cleared == (silence ? size_t(expected) * 2 * sizeof(float) : 0));
    }
  }
  // Corrupt channel counts must return failure before an overflowing clear.
  Encoder invalid{{{1, true}}, INT_MAX, 1};
  cleared = 0;
  assert(invalid.Run() == NS_ERROR_FAILURE);
  assert(cleared == 0);
  puts("PASS: real Opus copy block clamps wide durations and rejects clear-size overflow");
}
"""


class OpusChunkDurationTest(unittest.TestCase):
    def test_wide_duration_and_clear_size(self):
        check(SOURCE.read_text())


if __name__ == "__main__":
    unittest.main()
