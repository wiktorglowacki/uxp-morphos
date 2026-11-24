#!/usr/bin/env python3
"""Check the actual type-aware input accessible factory independent of frames."""
from pathlib import Path
import os
import subprocess
import tempfile

root=Path(__file__).resolve().parents[3]
source=(root/'accessible/base/nsAccessibilityService.cpp').read_text()
start=source.index('static Accessible* New_HTMLInput(')
end=source.index('\n}',start)+2
factory=source[start:end]
check=r'''
#include <algorithm>
#include <cassert>
#include <cctype>
#include <string>
constexpr int kNameSpaceID_None=0,eIgnoreCase=1;
namespace nsGkAtoms {const char* type="type";const char* checkbox="checkbox";const char* radio="radio";}
struct nsIContent {
 std::string type;
 bool AttrValueIs(int,const char*,const char* value,int mode) {
  assert(mode==eIgnoreCase);auto lower=type;
  std::transform(lower.begin(),lower.end(),lower.begin(),[](unsigned char c){return std::tolower(c);});
  return lower==value;
 }
};
struct Doc {};
struct Accessible {
 Doc* doc;int role;
 Accessible(Doc* d,int r):doc(d),role(r){}
 virtual ~Accessible()=default;
 Doc* Document(){return doc;}
};
struct HTMLCheckboxAccessible:Accessible {HTMLCheckboxAccessible(nsIContent*,Doc* d):Accessible(d,1){}};
struct HTMLRadioButtonAccessible:Accessible {HTMLRadioButtonAccessible(nsIContent*,Doc* d):Accessible(d,2){}};
'''+factory+r'''
int main() {
 Doc doc;Accessible parent(&doc,0);
 const char* values[]={"checkbox","CHECKBOX","ChEcKbOx","radio","RADIO","text","password","","unknown"};
 for(int i=0;i<9;++i) {
  nsIContent content{values[i]};Accessible* a=New_HTMLInput(&content,&parent);
  if(i<5){assert(a && a->doc==&doc && a->role==(i<3?1:2));}
  else assert(a==nullptr); // Other inputs still use the frame-specific fallback.
  delete a;
 }
}
'''
with tempfile.TemporaryDirectory(prefix='input-a11y-')as temp:
    cpp=Path(temp)/'check.cpp';exe=Path(temp)/'check';cpp.write_text(check)
    subprocess.run([os.environ.get('CXX','c++'),'-std=c++14','-Wall','-Wextra',
                    '-Werror',str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
print('PASS: actual input accessible factory handles mixed-case check/radio types, document ownership and other-input fallback')
