#!/usr/bin/env python3
"""Verify the historical Firefox54 normal-handler cancellation predicate.

Pass --source with the pinned upstream54 JSEventHandler.cpp for the independent
source comparison. --expect-modern is an intentional failing version control.
The registered browser fixture separately tests actual event dispatch.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=ROOT / 'dom/events/JSEventHandler.cpp')
    parser.add_argument('--expect-modern', action='store_true')
    args = parser.parse_args()
    source = args.source.read_text()
    normal = source.index('  MOZ_ASSERT(mTypedHandler.Type() == TypedEventHandler::eNormal);')
    start = source.index('  if (retval.isBoolean()', normal)
    end = source.index('  return NS_OK;', start) + len('  return NS_OK;')
    body = source[start:end]
    code = r'''
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
static void check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}}
struct Value {
 bool boolean,value;
 bool isBoolean()const{return boolean;}
 bool toBoolean()const{check(boolean,"nonboolean return must not be coerced");return value;}
};
struct Event {
 bool prevented=false,chrome=false;
 void PreventDefaultInternal(bool isChrome){prevented=true;chrome=isChrome;}
};
namespace nsGkAtoms {constexpr int onerror=1,onmouseover=2,onclick=3;}
constexpr int NS_OK=0;
static int run(Value retval,int mEventName,Event* event,bool isChromeHandler){
BODY
}
int main(){
 unsigned cases=0;
 for(bool chrome:{false,true})for(int name:{nsGkAtoms::onerror,nsGkAtoms::onmouseover,nsGkAtoms::onclick})
  for(Value value: {Value{true,true},Value{true,false},Value{false,true},Value{false,false}}){
   Event event;check(run(value,name,&event,chrome)==NS_OK,"normal handler succeeds");
   bool reversed=name==nsGkAtoms::onmouseover || (!EXPECT_MODERN && name==nsGkAtoms::onerror);
   check(event.prevented==(value.boolean && value.value==reversed),"handler cancellation matches selected historical version");
   check(!event.prevented || event.chrome==chrome,"caller chrome flag preserved");cases++;
  }
 std::printf("PASS: actual normal-handler predicate %u boolean/nonboolean, event-name and chrome states\n",cases);
}
'''.replace('BODY', body).replace('EXPECT_MODERN', 'true' if args.expect_modern else 'false')
    with tempfile.TemporaryDirectory(prefix='bluefox-node-error-') as directory:
        source = Path(directory) / 'probe.cpp'
        source.write_text(code)
        binary = Path(directory) / 'probe'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(source), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
