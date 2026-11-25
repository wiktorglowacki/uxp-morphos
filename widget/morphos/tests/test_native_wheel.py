#!/usr/bin/env python3
"""Exercise the production RAWKEY router and wheel dispatch, including releases."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

assert len(sys.argv) <= 2, 'optional argument: frozen nsWindow.cpp path'
source_path = Path(sys.argv[1]) if len(sys.argv) == 2 else Path(__file__).resolve().parents[1] / 'nsWindow.cpp'
source = source_path.read_text()
match = re.search(r'void\nnsWindow::DispatchWheel\(struct IntuiMessage\* aMessage\)\n\{.*?\n\}', source, re.S)
assert match
wheel = match.group()
match = re.search(r'    case IDCMP_RAWKEY: \{.*?\n    \}\n\n    case IDCMP_INTUITICKS:', source, re.S)
assert match
route = match.group().rsplit('\n\n    case IDCMP_INTUITICKS:', 1)[0]

stub = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
constexpr uint16_t IECODE_UP_PREFIX=0x80;
constexpr uint16_t NM_WHEEL_UP=0x7a,NM_WHEEL_DOWN=0x7b;
constexpr uint16_t NM_WHEEL_LEFT=0x7c,NM_WHEEL_RIGHT=0x7d,NM_BUTTON_FOURTH=0x7e;
constexpr int IDCMP_RAWKEY=1,eWheel=2;
namespace nsIDOMWheelEvent { constexpr int DOM_DELTA_LINE=1; }
struct nsIAtom {};
namespace nsGkAtoms { static nsIAtom backAtom, forwardAtom; static nsIAtom* Back=&backAtom; static nsIAtom* Forward=&forwardAtom; }
struct IntuiMessage { int Class=IDCMP_RAWKEY;uint16_t Code=0,Qualifier=0;int MouseX=0,MouseY=0; };
struct Point { int x,y; };
struct WidgetWheelEvent {
  bool trusted;int type;void* widget;int mDeltaMode=0;
  double mDeltaX=0,mDeltaY=0,mDeltaZ=0;int mLineOrPageDeltaX=0,mLineOrPageDeltaY=0;
  Point mRefPoint{0,0};uint16_t mModifiers=0,buttons=0;
  WidgetWheelEvent(bool t,int e,void* w):trusted(t),type(e),widget(w){}
};
int traces=0;
void MorphOSInputTrace(const char*,...) { ++traces; }
uint16_t ModifiersForQualifier(uint16_t q) { return q & 0xff; }
uint16_t ButtonMaskForQualifier(uint16_t q) { return q >> 8; }
struct nsWindow {
  std::vector<WidgetWheelEvent> events;std::vector<uint16_t> keys;std::vector<nsIAtom*> cmds;
  Point ClientPointForMessage(IntuiMessage* m) { return {m->MouseX-2,m->MouseY-24}; }
  void DispatchInputEvent(WidgetWheelEvent* e) { events.push_back(*e); }
  bool DispatchCommandEvent(nsIAtom* c) { cmds.push_back(c); return true; }
  void DispatchKey(IntuiMessage* m) { keys.push_back(m->Code); }
  void DispatchWheel(IntuiMessage*);
  void Raw(IntuiMessage* aMessage) { switch(aMessage->Class) {
@ROUTE@
    default:break;
  } }
};
@WHEEL@
void Event(const WidgetWheelEvent& e,int dx,int dy,nsWindow* w) {
  assert(e.trusted && e.type==eWheel && e.widget==w);
  assert(e.mDeltaMode==nsIDOMWheelEvent::DOM_DELTA_LINE);
  assert(e.mDeltaX==dx && e.mLineOrPageDeltaX==dx);
  assert(e.mDeltaY==dy && e.mLineOrPageDeltaY==dy);
  assert(e.mDeltaZ==0);
  assert(e.mRefPoint.x==101 && e.mRefPoint.y==202);
  assert(e.mModifiers==0x35 && e.buttons==0x92);
}
int main() {
  nsWindow w;IntuiMessage m;m.Qualifier=0x9235;m.MouseX=103;m.MouseY=226;
  // Four wheel press values emit scroll ticks, 4th/5th buttons emit Back/Forward,
  // and all corresponding releases are consumed.
  for(unsigned code=0;code<65536;++code) {
    m.Code=code;w.events.clear();w.keys.clear();w.cmds.clear();int before=traces;w.Raw(&m);
    if(code==NM_WHEEL_UP || code==NM_WHEEL_DOWN) {
      assert(w.events.size()==1 && w.keys.empty() && w.cmds.empty() && traces==before+1);
      Event(w.events[0],0,code==NM_WHEEL_UP?-3:3,&w);
    } else if(code==NM_WHEEL_LEFT || code==NM_WHEEL_RIGHT) {
      assert(w.events.size()==1 && w.keys.empty() && w.cmds.empty() && traces==before+1);
      Event(w.events[0],code==NM_WHEEL_LEFT?-1:1,0,&w);
    } else if(code==NM_BUTTON_FOURTH || code==0x7f) {
      assert(w.events.empty() && w.keys.empty() && w.cmds.size()==1 && traces==before);
      assert(w.cmds[0]==(code==NM_BUTTON_FOURTH?nsGkAtoms::Back:nsGkAtoms::Forward));
    } else if(code==0xfa || code==0xfb || code==0xfc || code==0xfd ||
              code==0xfe || code==0xff) {
      assert(w.events.empty() && w.keys.empty() && w.cmds.empty() && traces==before);
    } else {
      assert(w.events.empty() && w.cmds.empty() && w.keys.size()==1 && w.keys[0]==code && traces==before);
    }
  }
  // Equal press/release streams have equal magnitude and opposite direction.
  // A release alone must not cancel an UP tick or double a DOWN tick.
  for(uint16_t press:{NM_WHEEL_UP,NM_WHEEL_DOWN}) {
    w.events.clear();w.keys.clear();
    for(int i=0;i<32;++i) { m.Code=press;w.Raw(&m);m.Code=press|IECODE_UP_PREFIX;w.Raw(&m); }
    assert(w.events.size()==32 && w.keys.empty());
    int sum=0;for(const auto& e:w.events){Event(e,0,press==NM_WHEEL_UP?-3:3,&w);sum+=e.mLineOrPageDeltaY;}
    assert(sum==(press==NM_WHEEL_UP?-96:96));
  }
  // Raw ordinary-key releases retain their complete original code.
  w.keys.clear();w.events.clear();for(uint16_t key:{0x20,0xa0,0x50,0xd0}) {m.Code=key;w.Raw(&m);}
  assert((w.keys==std::vector<uint16_t>{0x20,0xa0,0x50,0xd0}) && w.events.empty());
  std::puts("PASS 65536 RAWKEY routes, balanced up/down streams and event metadata");
}
'''
unit = stub.replace('@ROUTE@', route).replace('@WHEEL@', wheel)
with tempfile.TemporaryDirectory(prefix='morphos-wheel-') as folder:
    folder = Path(folder)
    file, binary = folder/'check.cpp', folder/'check'
    file.write_text(unit)
    subprocess.run(['c++','-std=c++11','-Wall','-Wextra','-Werror',str(file),'-o',str(binary)],check=True)
    subprocess.run([str(binary)],check=True)
