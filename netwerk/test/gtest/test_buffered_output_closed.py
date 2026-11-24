#!/usr/bin/env python3
"""Exercise actual buffered output bodies with a minimal host sink.

Native XPCOM coverage is in the registered writeFrom xpcshell test.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "netwerk/base/nsBufferedStreams.cpp"


def body(source, name):
    start = source.index("{", source.index("nsBufferedOutputStream::" + name + "("))
    end, depth = start + 1, 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def check(source):
    code = CPP
    for name in ("Write", "WriteSegments", "Flush"):
        code = code.replace("@" + name + "@", body(source, name))
    with tempfile.TemporaryDirectory(prefix="buffered-closed-") as temp:
        cpp, exe = Path(temp) / "check.cpp", Path(temp) / "check"
        cpp.write_text(code)
        subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror",
                        str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=3)


CPP = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
using nsresult = int;
#define NS_OK 0
#define NS_BASE_STREAM_CLOSED 1
#define NS_ERROR_FAILURE 2
#define NS_FAILED(rv) ((rv) != NS_OK)
#define NS_ASSERTION(c, message) ((void)0)
struct Sink {
  int calls = 0;
  nsresult Write(const char*, uint32_t count, uint32_t* written) {
    ++calls; *written = count; return NS_OK;
  }
};
struct nsBufferedOutputStream;
using nsReadSegmentFun = nsresult (*)(nsBufferedOutputStream*, void*, char*, uint32_t, uint32_t, uint32_t*);
struct nsBufferedOutputStream {
  char storage[4];
  char* mBuffer = storage;
  uint32_t mBufferSize = 4, mCursor = 0, mFillPoint = 0;
  int64_t mBufferStartOffset = 0;
  struct Sink sink;
  struct Sink* mStream = &sink;
  struct Sink* Sink() { return mStream; }
  nsresult Write(const char*, uint32_t, uint32_t*);
  nsresult WriteSegments(nsReadSegmentFun, void*, uint32_t, uint32_t*);
  nsresult Flush();
};
nsresult nsBufferedOutputStream::Write(const char* buf, uint32_t count, uint32_t* result) @Write@
nsresult nsBufferedOutputStream::WriteSegments(nsReadSegmentFun reader, void* closure, uint32_t count, uint32_t* _retval) @WriteSegments@
nsresult nsBufferedOutputStream::Flush() @Flush@
static int reads;
nsresult Read(nsBufferedOutputStream*, void*, char* dest, uint32_t, uint32_t count, uint32_t* read) {
  ++reads; std::memset(dest, 'y', count); *read = count; return NS_OK;
}
int main() {
  nsBufferedOutputStream closed;
  closed.mStream = nullptr; closed.mBuffer = nullptr; closed.mBufferSize = 0;
  uint32_t written = 99;
  assert(closed.Write("x", 1, &written) == NS_BASE_STREAM_CLOSED && written == 0);
  assert(closed.Write("", 0, &written) == NS_BASE_STREAM_CLOSED && written == 0);
  assert(closed.WriteSegments(Read, nullptr, 1, &written) == NS_BASE_STREAM_CLOSED && written == 0);
  assert(reads == 0 && closed.Flush() == NS_OK);
  nsBufferedOutputStream open;
  assert(open.Flush() == NS_OK && open.sink.calls == 0);
  assert(open.Write("xy", 2, &written) == NS_OK && written == 2);
  assert(open.Flush() == NS_OK && open.sink.calls == 1);
  assert(open.Flush() == NS_OK && open.sink.calls == 1);
  assert(open.WriteSegments(Read, nullptr, 2, &written) == NS_OK && written == 2);
  assert(reads == 1 && open.Flush() == NS_OK && open.sink.calls == 2);
  puts("PASS: real buffered Write/WriteSegments reject closed output and skip empty sink writes");
}
"""


class BufferedOutputClosedTest(unittest.TestCase):
    def test_closed_writes_and_empty_flush(self):
        check(SOURCE.read_text())


if __name__ == "__main__":
    unittest.main()
