#!/usr/bin/env python3
"""Exercise the actual pre-CC fixup method's GC/fixup ordering and retry bound."""
from pathlib import Path
import os
import subprocess
import tempfile

source = Path(__file__).resolve().parents[1] / 'base/nsCycleCollector.cpp'
text = source.read_text()
start = text.index('void\nnsCycleCollector::FixGrayBits(')
end = text.index('\nbool\nnsCycleCollector::IsIncrementalGCInProgress()', start)
body = text[start:end]
support = r'''
#include <cassert>
#include <cstdint>
#include <string>
#define MOZ_RELEASE_ASSERT(c) assert(c)
namespace JS { namespace gcreason { enum Reason { SHUTDOWN_CC, CC_FORCED }; } }
struct TimeLog { void Checkpoint(const char*) {} };
struct Context {
  bool valid = false;
  int gcs = 0, fixups = 0, requiredGCs = 1;
  JS::gcreason::Reason reason = JS::gcreason::CC_FORCED;
  void FixWeakMappingGrayBits() { ++fixups; if (gcs) valid = gcs >= requiredGCs; }
  bool AreGCGrayBitsValid() { return valid; }
  void GarbageCollect(JS::gcreason::Reason r) { ++gcs; reason = r; valid = false; }
};
struct nsCycleCollector {
  Context* mJSContext;
  struct { bool mForcedGC = false; } mResults;
  void CheckThreadSafety() {}
  void FixGrayBits(bool, TimeLog&);
};
'''
tests = r'''
int main(int argc, char**) {
  TimeLog log;
  Context cx;
  nsCycleCollector cc{&cx, {}};
  if (argc > 1) {
    cx.requiredGCs = 3;
    cc.FixGrayBits(true, log);
    return 0;
  }
  cc.FixGrayBits(false, log);
  assert(cx.gcs == 1 && cx.fixups == 2 && cx.valid && cc.mResults.mForcedGC);
  cx = Context{};
  cx.requiredGCs = 2;
  cc.FixGrayBits(false, log);
  assert(cx.gcs == 2 && cx.fixups == 3 && cx.valid);
  cx = Context{};
  cx.valid = true;
  cc.FixGrayBits(false, log);
  assert(cx.gcs == 0 && cx.fixups == 1);
  cc.FixGrayBits(true, log);
  assert(cx.gcs == 1 && cx.reason == JS::gcreason::SHUTDOWN_CC && cx.valid);
  cc.mJSContext = nullptr;
  cc.FixGrayBits(false, log);
}
'''
with tempfile.TemporaryDirectory(prefix='cc-gray-bits-') as temp:
    cpp = Path(temp) / 'check.cpp'
    exe = Path(temp) / 'check'
    cpp.write_text(support + body + tests)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++14', '-Wall', '-Wextra',
                    '-Werror', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    bounded = subprocess.run([str(exe), 'exhaust'], capture_output=True)
    assert bounded.returncode != 0, 'Invalid gray state must hit the release assertion'
print('PASS: actual CC method fixes after GC, retries once, preserves fast/shutdown paths and bounds invalid-state retries')
