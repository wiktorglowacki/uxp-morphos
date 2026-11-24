#!/usr/bin/env python3
"""Compile the candidate's exact three trace guards with narrow test doubles."""
from pathlib import Path
import argparse, os, subprocess, tempfile
parser=argparse.ArgumentParser()
parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[1] / 'nsWindow.cpp')
args=parser.parse_args()
s=args.source.read_text()
helper = s[s.index('static bool\nTracePaintEnabled()'):s.index('/* static */ void\nnsWindow::PaintDirtyWindows()')]
def guard(needle):
    pos = s.index(needle)
    start = s.rfind('  if (TracePaintEnabled()) {', 0, pos)
    end = s.index('\n  }', pos) + len('\n  }')
    return s[start:end]
a,b,c = [guard(x) for x in ('MorphOSTrace("paint-dirty:', 'MorphOSTrace("invalidate win=', 'MorphOSTrace("paint: %dx%d region')]
source = r'''#include <cstdlib>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cassert>
#include <string>
#include <vector>
static std::vector<std::string> traces;
static void MorphOSTrace(const char *fmt, ...) { char out[256]; va_list ap; va_start(ap,fmt); vsnprintf(out,sizeof out,fmt,ap); va_end(ap); traces.emplace_back(out); }
''' + helper + r'''
struct Rect { int x=1,y=2,width=3,height=4; };
struct Dirty { bool IsEmpty(){return false;} };
struct Region { int boundsCalls=0; Rect GetBounds(){++boundsCalls;return Rect();} };
struct Windows { int Length(){return 2;} };
struct Win { Dirty mDirtyRegion; Rect mBounds; int visited=0;
  void run() { Windows windows; Rect aRect; Region region;
''' + a + '\n' + b + '\n' + c + r'''
    ++visited;
    bool enabled=getenv("MOZ_MORPHOS_TRACE_PAINT") != nullptr;
    assert(visited==1);
    assert(region.boundsCalls == (enabled ? 4 : 0));
    assert(traces.size()==(enabled?3u:0u));
    if(enabled){ assert(traces[0]=="paint-dirty: 2 window(s)"); assert(traces[1].find("invalidate win=")==0); assert(traces[2]=="paint: 3x4 region 1,2 3x4"); }
    if(enabled) unsetenv("MOZ_MORPHOS_TRACE_PAINT"); else setenv("MOZ_MORPHOS_TRACE_PAINT", "1", 1);
    assert(TracePaintEnabled()==enabled); // presence is cached for this process
  }
};
int main(){ Win w; w.run(); puts("PASS"); }
'''
with tempfile.TemporaryDirectory() as tmp:
    cpp=Path(tmp)/'check.cpp'; exe=Path(tmp)/'check'; cpp.write_text(source)
    subprocess.run(['c++','-std=c++11','-Wall','-Wextra','-Werror',str(cpp),'-o',str(exe)],check=True)
    env=os.environ.copy(); env.pop('MOZ_MORPHOS_TRACE_PAINT',None)
    subprocess.run([str(exe)],env=env,check=True)
    env['MOZ_MORPHOS_TRACE_PAINT']='1'; subprocess.run([str(exe)],env=env,check=True)
    env['MOZ_MORPHOS_TRACE_PAINT']=''; subprocess.run([str(exe)],env=env,check=True)
print('exact candidate guards: default off / opt-in on / empty present / cached value passed')
