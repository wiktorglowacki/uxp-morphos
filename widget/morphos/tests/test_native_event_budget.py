#!/usr/bin/env python3
"""Compile actual MorphOS drain/paint ordering; deterministic fairness, not speed.

An optional nsAppShell.cpp path supports the retained old-source negative control.
"""
from pathlib import Path
import re
import resource
import subprocess
import sys
import tempfile

source_path = Path(sys.argv[1]) if len(sys.argv) == 2 else Path(__file__).resolve().parents[1] / 'nsAppShell.cpp'
source = source_path.read_text()
parts = []
for name in ['ProcessNextNativeEvent', 'DrainIDCMPPort']:
    match = re.search(r'bool\nnsAppShell::' + name + r'\(.*?\n\{.*?\n\}', source, re.S)
    assert match, name
    parts.append(match.group())

stub = r'''
#include <cassert>
#include <cstdint>
#include <deque>
#include <vector>
#include <cstdio>
using PRIntervalTime = uint32_t;
using UWORD = uint16_t;
using ULONG = uint32_t;
enum {
  SIGBREAKF_CTRL_C = 0x1000,
  IDCMP_MOUSEMOVE = 0x10,
  IEQUALIFIER_LEFTBUTTON = 0x4000,
  IEQUALIFIER_RBUTTON = 0x2000,
  IEQUALIFIER_MIDBUTTON = 0x1000
};
static uint32_t now, cost, initial, total, created, dispatched, replies, quitCount;
static ULONG pendingSignals;
static int paintAt, callbackAt;
static bool replenishing, queuedWake;
static std::vector<unsigned> order;
PRIntervalTime PR_IntervalNow() { return now; }
PRIntervalTime PR_MillisecondsToInterval(uint32_t x) { return x; }
struct Flag {
  bool value = false;
  bool exchange(bool v) { bool old=value;value=v;return old; }
  operator bool() const { return value; }
};
struct Message {};
struct IntuiMessage : Message { void* IDCMPWindow; unsigned Class=0; UWORD Qualifier=0; unsigned ordinal=0; };
struct MsgPort { std::deque<IntuiMessage*> queue; };
static MsgPort port;
static IntuiMessage messages[300];
void enqueue() {
  assert(created < 300); auto& m=messages[created];
  m.IDCMPWindow=&port; m.Class=0; m.Qualifier=0; m.ordinal=created++; port.queue.push_back(&m);
}
Message* GetMsg(MsgPort* p) {
  if(p->queue.empty()) return nullptr;
  auto* m=p->queue.front();p->queue.pop_front();return m;
}
void ReplyMsg(Message*) { ++replies; }
ULONG SetSignal(ULONG newSignals, ULONG mask) {
  ULONG old = pendingSignals;
  pendingSignals = (pendingSignals & ~mask) | (newSignals & mask);
  return old;
}
ULONG Wait(ULONG) { assert(false && "unexpected blocking wait"); return 0; }
template<class T> struct RefPtr {
  T* p=nullptr;
  RefPtr()=default;
  RefPtr(T* v):p(v) {}
  operator bool() const {return p;}
  T* operator->() const {return p;}
  RefPtr<T> forget() { T* t=p; p=nullptr; return RefPtr<T>(t); }
};
struct nsWindow {
  static nsWindow* FindWindow(void*) { static nsWindow w;return &w; }
  static void PaintDirtyWindows() { paintAt=now; }
  void OnIDCMPMessage(IntuiMessage* m) {
    assert(replies == dispatched+1); // reply before callback retained
    order.push_back(m->ordinal);++dispatched;now+=cost;
    queuedWake=true; // Gecko event dispatched from a native callback
    if(replenishing && created<total) enqueue();
  }
};
struct nsAppShell {
  MsgPort* mIDCMPPort=&port; unsigned mSignalMask=1; ULONG mMuiSignals=0;
  Flag mPaintRequested;bool mBreakQuitRequested=false;unsigned mPaintCount=0,mIdcmpCount=0;
  bool ProcessNextNativeEvent(bool);bool DrainIDCMPPort();
  bool DrainWakePort() { bool q=queuedWake;queuedWake=false;return q; }
  bool DrainMUI(uint32_t) { return false; }
  bool screenNotify=false; // a screennotify.library message, off by default
  bool DrainScreenNotifyPort() { bool q=screenNotify;screenNotify=false;return q; }
  bool workbench=false;
  bool DrainWorkbenchPort() { bool q=workbench;workbench=false;return q; }
  bool remote=false;
  bool DrainRemotePort() { bool q=remote;remote=false;return q; }
  bool arexx=false;
  bool DrainARexxPort() { bool q=arexx;arexx=false;return q; }
  bool quitCancels=false;
  void HandleBreakQuit() {
    if (mBreakQuitRequested) return;
    mBreakQuitRequested = true;
    ++quitCount;
    if (quitCancels) mBreakQuitRequested = false;
  }
  void NativeEventCallback() { if(callbackAt<0)callbackAt=now; }
  void TraceRates() {}
};
static void reset(unsigned n,unsigned duration,bool replenish) {
  now=created=dispatched=replies=quitCount=0;pendingSignals=0;paintAt=callbackAt=-1;
  cost=duration;total=n;replenishing=replenish;queuedWake=false;
  order.clear();port.queue.clear();initial=replenish?(n?1:0):n;
  for(unsigned i=0;i<initial;i++)enqueue();
}
'''

checks = r'''
int main() {
  reset(0,1,false);nsAppShell empty;
  assert(!empty.ProcessNextNativeEvent(false));assert(paintAt==-1);
  for(bool replenish : {false,true}) {
    reset(256,1,replenish);nsAppShell app;app.mPaintRequested.value=true;
    assert(app.ProcessNextNativeEvent(false));
    assert(dispatched==10 && paintAt==10 && !port.queue.empty());

    assert(callbackAt==-1); // wake queued during callback cannot run mid-drain
    app.ProcessNextNativeEvent(false);assert(callbackAt==paintAt);
    while(!port.queue.empty()) app.ProcessNextNativeEvent(false);
    assert(dispatched==256 && replies==256 && order.size()==256);
    for(unsigned i=0;i<order.size();i++)assert(order[i]==i);
  }
  reset(20,1,false);nsAppShell pending;
  assert(pending.ProcessNextNativeEvent(true));
  assert(pending.ProcessNextNativeEvent(true));
  assert(dispatched==20 && replies==20 && port.queue.empty());
  reset(1,35,false);nsAppShell slow;slow.mPaintRequested.value=true;
  slow.ProcessNextNativeEvent(false);assert(dispatched==1 && paintAt==35);
  // A single synchronous callback is indivisible; a budget cannot preempt JS.
  reset(4,1,false);nsAppShell shortBatch;shortBatch.mPaintRequested.value=true;
  shortBatch.ProcessNextNativeEvent(false);assert(dispatched==4 && paintAt==4);
  reset(20,1,false);now=UINT32_MAX-5;nsAppShell wrap;
  wrap.ProcessNextNativeEvent(false);
  assert(dispatched==10); // PRIntervalTime unsigned subtraction crosses wrap

  // A screen notification alone counts as handled: no blocking Wait().
  reset(0,1,false);nsAppShell screen;screen.screenNotify=true;
  assert(screen.ProcessNextNativeEvent(true) && dispatched==0 && paintAt==-1);

  // SIGBREAKF_CTRL_C initiates quit once while shutting down and clears the signal.
  reset(0,1,false);pendingSignals=SIGBREAKF_CTRL_C;nsAppShell brk;
  assert(brk.ProcessNextNativeEvent(true) && quitCount==1 && pendingSignals==0);
  pendingSignals=SIGBREAKF_CTRL_C;
  assert(brk.ProcessNextNativeEvent(false) && quitCount==1 && pendingSignals==0);
  // If quit was cancelled (e.g. close-tabs prompt), a subsequent Ctrl-C works.
  reset(0,1,false);pendingSignals=SIGBREAKF_CTRL_C;nsAppShell cancelled;cancelled.quitCancels=true;
  assert(cancelled.ProcessNextNativeEvent(true) && quitCount==1 && pendingSignals==0);
  pendingSignals=SIGBREAKF_CTRL_C;
  assert(cancelled.ProcessNextNativeEvent(true) && quitCount==2 && pendingSignals==0);
  puts("PASS empty/finite/replenished/FIFO/reply/slow/short/wrap/screen-notify/ctrl-c controls");
}
'''

with tempfile.TemporaryDirectory(prefix='morphos-idcmp-') as folder:
    cpp = Path(folder) / 'check.cpp'
    binary = Path(folder) / 'check'
    cpp.write_text(stub + '\n'.join(parts) + checks)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror',
                    str(cpp), '-o', str(binary)], check=True)
    def no_core():
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    subprocess.run([str(binary)], check=True, preexec_fn=no_core)
print('PASS actual native drain budget: FIFO/replies/paint/wake, finite/replenished, empty/short/slow/wrap')
