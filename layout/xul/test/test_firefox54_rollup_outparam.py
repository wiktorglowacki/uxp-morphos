#!/usr/bin/env python3
"""Exercise both production Rollup entries through their early-false paths."""
from pathlib import Path
import os
import subprocess
import tempfile

root=Path(__file__).resolve().parents[3]

def entry(path,name):
    source=(root/path).read_text()
    start=source.index(name+'::Rollup(')
    brace=source.index('\n{',start)
    end=source.index('\n  }',source.index('return false;',brace))+4
    return 'bool\n'+source[start:end]+'\n  return true;\n}\n'

methods=entry('layout/forms/nsComboboxControlFrame.cpp','nsComboboxControlFrame')
methods+=entry('layout/xul/nsXULPopupManager.cpp','nsXULPopupManager')
check=r'''
#include <cassert>
#include <cstdint>
struct nsIntPoint {};
struct nsIContent {};
struct Widget {void CaptureRollupEvents(void*,bool){}};
struct nsComboboxControlFrame {
 bool mDroppedDown=false;
 bool Rollup(uint32_t,bool,const nsIntPoint*,nsIContent**);
};
struct nsXULPopupManager {
 static bool sDevtoolsDisableAutoHide;
 Widget* mWidget=nullptr;
 bool Rollup(uint32_t,bool,const nsIntPoint*,nsIContent**);
};
bool nsXULPopupManager::sDevtoolsDisableAutoHide=true;
'''+methods+r'''
int main() {
 nsIContent stale;nsIContent* out=&stale;
 nsComboboxControlFrame combo;
 assert(!combo.Rollup(0,false,nullptr,&out) && out==nullptr);
 assert(!combo.Rollup(0,false,nullptr,nullptr));
 nsXULPopupManager popup;Widget widget;popup.mWidget=&widget;out=&stale;
 assert(!popup.Rollup(0,false,nullptr,&out) && out==nullptr);
 assert(!popup.Rollup(0,false,nullptr,nullptr));
 popup.mWidget=nullptr;out=&stale;
 assert(!popup.Rollup(0,false,nullptr,&out) && out==nullptr);
}
'''
with tempfile.TemporaryDirectory(prefix='rollup-outparam-')as temp:
    cpp=Path(temp)/'check.cpp';exe=Path(temp)/'check';cpp.write_text(check)
    subprocess.run([os.environ.get('CXX','c++'),'-std=c++14','-Wall','-Wextra',
                    '-Werror','-Wno-unused-parameter',str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
print('PASS: both real Rollup entry paths clear stale out pointers on false and accept null outputs')
