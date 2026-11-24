#!/usr/bin/env python3
"""Compile the real text visibility walk and exercise skipped continuations."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[3]
source = Path(sys.argv[1]) if len(sys.argv) > 1 else root / 'layout/generic/nsTextFrame.cpp'
text = source.read_text()
start = text.index('nsTextFrame::CheckVisibility(')
method = text[start:text.index('\n}', start) + 2]
check = r'''
#include <cassert>
#include <cstdint>
#include <stdexcept>
using nsresult = int;
const int NS_ERROR_NULL_POINTER = 1;
const int NS_OK = 0;
const int FOUND = 1;
struct nsPresContext {};
struct nsTextFrame {
  bool visible;
  nsTextFrame* next;
  int visits = 0;
  nsTextFrame(bool v, nsTextFrame* n = nullptr) : visible(v), next(n) {}
  nsTextFrame* GetNextContinuation() { return next; }
  int PeekOffsetNoAmount(bool, int*) {
    // Fail promptly if the production walk cycles instead of hanging this test.
    if (++visits > 4) throw std::runtime_error("continuation revisited");
    return visible ? FOUND : 0;
  }
  nsresult CheckVisibility(nsPresContext*, int32_t, int32_t, bool, bool*, bool*);
};
nsresult
''' + method + r'''
int main() {
  bool result = false, finished = false;
  nsTextFrame tail(true), middle(false, &tail), head(false, &middle);
  assert(head.CheckVisibility(nullptr, 0, 0, true, &finished, &result) == NS_OK);
  assert(result && head.visits == 1 && middle.visits == 1 && tail.visits == 1);
  tail.visible = false;
  head.visits = middle.visits = tail.visits = 0;
  assert(head.CheckVisibility(nullptr, 0, 0, true, &finished, &result) == NS_OK);
  assert(!result && head.visits == 1 && middle.visits == 1 && tail.visits == 1);
  nsTextFrame first(true, &middle);
  assert(first.CheckVisibility(nullptr, 0, 0, true, &finished, &result) == NS_OK);
  assert(result && first.visits == 1 && middle.visits == 1);
  nsTextFrame single(false);
  assert(single.CheckVisibility(nullptr, 0, 0, true, &finished, &result) == NS_OK);
  assert(!result && single.visits == 1);
  assert(single.CheckVisibility(nullptr, 0, 0, true, &finished, nullptr)
         == NS_ERROR_NULL_POINTER);
}
'''
with tempfile.TemporaryDirectory(prefix='text-visibility-') as temp:
    cpp = Path(temp) / 'check.cpp'
    exe = Path(temp) / 'check'
    cpp.write_text(check)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++11', '-Wall', '-Wextra',
                    '-Werror', '-Wno-unused-parameter', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=5)
print('PASS: actual visibility walk reaches later visible text, exhausts all skipped text, and preserves early/null-result paths')
