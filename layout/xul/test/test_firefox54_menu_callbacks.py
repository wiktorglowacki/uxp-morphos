#!/usr/bin/env python3
"""Exercise the production menu reflow callback lifecycle without a browser."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / 'layout/xul/nsMenuFrame.cpp').read_text()

def method(name):
    start = source.index('nsMenuFrame::' + name + '(')
    start = source.rfind('\n', 0, start) + 1
    end = source.index('\n}', start) + 2
    return source[start:end]

def callback_block(name):
    text = method(name)
    start = text.index('  if (')
    end = text.index('\n  }', start) + 4
    return text[start:end]

finished = method('ReflowFinished')
canceled = method('ReflowCallbackCanceled')
post = callback_block('Init')
cancel = callback_block('DestroyFrom')
check = r"""
#include <algorithm>
#include <cassert>
#include <vector>
struct nsMenuFrame;
struct Shell {
  std::vector<nsMenuFrame*> queue;
  void PostReflowCallback(nsMenuFrame* f) { queue.push_back(f); }
  void CancelReflowCallback(nsMenuFrame* f) {
    queue.erase(std::remove(queue.begin(), queue.end(), f), queue.end());
  }
};
struct Context {
  Shell shell;
  Shell* PresShell() { return &shell; }
};
struct nsMenuFrame {
  Context* context;
  bool mReflowCallbackPosted = false;
  bool destroyDuringUpdate = false;
  int updates = 0;
  explicit nsMenuFrame(Context* c) : context(c) {}
  Context* PresContext() { return context; }
  void UpdateMenuType() {
    ++updates;
    // The flag must be cleared before callbacks can destroy the frame.
    assert(!mReflowCallbackPosted);
    if (destroyDuringUpdate) DestroyFrom();
  }
  bool ReflowFinished();
  void ReflowCallbackCanceled();
  void Init() {
""" + post + r"""
  }
  void DestroyFrom() {
""" + cancel + r"""
  }
};
bool
""" + finished + '\nvoid\n' + canceled + r"""
int main() {
  Context c;
  nsMenuFrame first(&c), removed(&c), reentrant(&c);
  first.Init(); first.Init();
  assert(c.shell.queue.size() == 1);
  removed.Init(); removed.DestroyFrom();
  assert(!removed.mReflowCallbackPosted && c.shell.queue.size() == 1);
  reentrant.destroyDuringUpdate = true;
  reentrant.Init();
  while (!c.shell.queue.empty()) {
    auto* f = c.shell.queue.front();
    c.shell.queue.erase(c.shell.queue.begin());
    assert(f->ReflowFinished());
  }
  assert(first.updates == 1 && removed.updates == 0 && reentrant.updates == 1);
  first.Init(); c.shell.queue.clear(); first.ReflowCallbackCanceled();
  assert(!first.mReflowCallbackPosted);
  first.Init(); first.DestroyFrom();
  assert(c.shell.queue.empty());
  std::vector<nsMenuFrame> many;
  many.reserve(4096);
  for (int i=0; i<4096; ++i) { many.emplace_back(&c); many.back().Init(); }
  for (auto& f : many) f.DestroyFrom();
  assert(c.shell.queue.empty());
}
"""
with tempfile.TemporaryDirectory(prefix='menu-callbacks-') as temp:
    cpp = Path(temp) / 'check.cpp'
    exe = Path(temp) / 'check'
    cpp.write_text(check)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++14', '-Wall', '-Wextra',
                    '-Werror', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: menu callback deduplication, cancellation, reentrant destruction and 4096 pending frames')
