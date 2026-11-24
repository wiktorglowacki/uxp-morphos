#!/usr/bin/env python3
"""Run actual HTTP2 commitment, early-read prefix and finish/replay bodies.

Adapters model streams/sockets/storage; this is not a negotiated TLS0RTT test.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "netwerk/protocol/http/Http2Session.cpp"


def body(source, name):
    start = source.index("{", source.index("Http2Session::" + name + "("))
    end, depth = start + 1, 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def check(source):
    code = CPP
    for name in ("CommitToSegmentSize", "RealignOutputQueue", "FlushOutputQueue", "Finish0RTT"):
        code = code.replace("@" + name + "@", body(source, name))
    read = body(source, "ReadSegmentsAgain")
    start = read.index("  uint32_t earlyDataUsed = 0;")
    end = read.index("  // Not every permutation", start)
    code = code.replace("@READ_PREFIX@", read[start:end])
    with tempfile.TemporaryDirectory(prefix="http2-early-") as temp:
        cpp, exe = Path(temp) / "check.cpp", Path(temp) / "check"
        cpp.write_text(code)
        subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror",
                        str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


CPP = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <vector>
using nsresult = int;
#define NS_OK 0
#define NS_BASE_STREAM_WOULD_BLOCK 1
#define NS_ERROR_NET_RESET 2
#define NS_ERROR_FAILURE 3
#define NS_FAILED(rv) ((rv) != NS_OK)
#define NS_SUCCEEDED(rv) ((rv) == NS_OK)
#define MOZ_ASSERT(c, ...) assert(c)
#define LOG3(args) ((void)0)
struct Http2Session;
struct Reader {
  int calls = 0;
  nsresult OnReadSegment(const char*, uint32_t n, uint32_t* read) {
    ++calls; *read = n; return NS_OK;
  }
};
struct Http2Stream {
  uint32_t id = 0, assigned = 5;
  nsresult result = NS_OK;
  bool allows = true, attempted = true, finished = false, restart = false, alpn = false;
  uint32_t StreamID() { return id; }
  bool Do0RTT() { return allows; }
  bool RequestBlockedOnRead() { return false; }
  bool BlockedOnRwin() { return false; }
  nsresult ReadSegments(Http2Session*, uint32_t, uint32_t* read) { id = assigned; *read = 7; return result; }
  void Finish0RTT(bool aRestart, bool aAlpn) { attempted = false; finished = true; restart = aRestart; alpn = aAlpn; }
};
struct IDs : std::vector<uint32_t> {
  bool Contains(uint32_t id) { return std::find(begin(), end(), id) != end(); }
  void AppendElement(uint32_t id) { push_back(id); }
  size_t Length() { return size(); }
  void Clear() { clear(); }
};
struct StreamMap : std::map<uint32_t, Http2Stream*> {
  Http2Stream* Get(uint32_t id) { auto i = find(id); return i == end() ? nullptr : i->second; }
};
struct Http2Session {
  static const uint32_t kQueueReserved = 4, kQueueMinimumCleanup = 8, kQueueTailRoom = 8;
  bool mAttemptingEarlyData = true, mCleanShutdown = false, closed = false;
  uint32_t mOutputQueueUsed = 3, mOutputQueueSent = 0, mOutputQueueSize = 64, mGoAwayID = 9;
  std::unique_ptr<char[]> mOutputQueueBuffer{new char[128]()};
  Reader reader;
  Reader* mSegmentReader = &reader;
  IDs m0RTTStreams;
  StreamMap mStreamIDHash;
  int receives = 0;
  void ResumeRecv() { ++receives; }
  void SetWriteCallbacks() {}
  void Close(nsresult reason) { assert(reason == NS_ERROR_NET_RESET); closed = true; }
  void EnsureOutputBuffer(uint32_t extra) { mOutputQueueSize = mOutputQueueUsed + extra; assert(mOutputQueueSize <= 128); }
  nsresult CommitToSegmentSize(uint32_t, bool);
  void RealignOutputQueue();
  void FlushOutputQueue();
  nsresult Finish0RTT(bool, bool);
  nsresult ReadPrefix(Http2Stream* stream, uint32_t count, uint32_t* countRead) {
    nsresult rv;
@READ_PREFIX@
    return rv;
  }
};
nsresult Http2Session::CommitToSegmentSize(uint32_t count, bool forceCommitment) @CommitToSegmentSize@
void Http2Session::RealignOutputQueue() @RealignOutputQueue@
void Http2Session::FlushOutputQueue() @FlushOutputQueue@
nsresult Http2Session::Finish0RTT(bool aRestart, bool aAlpnChanged) @Finish0RTT@
int main() {
  Http2Session early;
  assert(early.CommitToSegmentSize(4, false) == NS_OK);
  assert(early.reader.calls == 0 && early.mOutputQueueSent == 0 && early.mOutputQueueUsed == 3);
  early.mOutputQueueSize = 8;
  assert(early.CommitToSegmentSize(4, false) == NS_BASE_STREAM_WOULD_BLOCK);
  assert(early.reader.calls == 0 && early.mOutputQueueSent == 0);
  assert(early.CommitToSegmentSize(4, true) == NS_OK);
  assert(early.reader.calls == 0 && early.mOutputQueueUsed == 3);
  Http2Session normal;
  normal.mAttemptingEarlyData = false;
  assert(normal.CommitToSegmentSize(4, false) == NS_OK);
  assert(normal.reader.calls == 1 && normal.mOutputQueueUsed == 0);
  for (int result : {NS_OK, NS_BASE_STREAM_WOULD_BLOCK, NS_ERROR_FAILURE}) {
    for (uint32_t assigned : {uint32_t(0), uint32_t(5)}) {
      Http2Session session;
      Http2Stream stream; stream.result = result; stream.assigned = assigned;
      uint32_t read = 0;
      assert(session.ReadPrefix(&stream, 32, &read) == result);
      assert(read == 10 && session.m0RTTStreams.size() == 1 && session.m0RTTStreams[0] == assigned);
      assert(session.ReadPrefix(&stream, 32, &read) == result);
      assert(session.m0RTTStreams.size() == 1);
      if (assigned) session.mStreamIDHash[assigned] = &stream;
      assert(session.Finish0RTT(true, false) == NS_OK);
      assert(stream.finished == bool(assigned));
      assert(session.m0RTTStreams.empty() && !session.mAttemptingEarlyData && session.mOutputQueueUsed == 3);
    }
  }
  for (bool restart : {false, true}) {
    for (bool changed : {false, true}) {
      Http2Session session;
      Http2Stream stream; stream.id = 5;
      session.m0RTTStreams.push_back(5); session.mStreamIDHash[5] = &stream;
      session.mOutputQueueSent = 2;
      assert(session.Finish0RTT(restart, changed) == NS_OK);
      assert(stream.finished && !stream.attempted && stream.restart == changed && stream.alpn == changed);
      assert(session.closed == (restart && changed));
      assert(session.receives == (restart ? 0 : 1));
      assert(!session.mAttemptingEarlyData && session.m0RTTStreams.empty());
      assert(session.mOutputQueueUsed == (restart && !changed ? 3u : 1u));
    }
  }
  Http2Session closed;
  closed.m0RTTStreams.push_back(9);
  assert(closed.Finish0RTT(true, true) == NS_OK && closed.closed && closed.mCleanShutdown && closed.mGoAwayID == 0);
  Http2Session denied;
  Http2Stream stream; stream.allows = false;
  uint32_t read = 0;
  assert(denied.ReadPrefix(&stream, 32, &read) == NS_BASE_STREAM_WOULD_BLOCK && denied.m0RTTStreams.empty());
  puts("PASS: actual HTTP2 early-data copy/record/replay bodies preserve queue and assigned stream IDs");
}
"""


class Http2EarlyDataTest(unittest.TestCase):
    def test_commit_assignment_and_replay(self):
        check(SOURCE.read_text())


if __name__ == "__main__":
    unittest.main()
