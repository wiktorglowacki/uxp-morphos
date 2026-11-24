#!/usr/bin/env python3
"""Exercise the actual drag-title body and actual ErrorResult cleanup policies."""
from pathlib import Path
import argparse
import subprocess
import tempfile


def body(text, name):
    start = text.index(name)
    opening = text.index('{', start)
    depth = 0
    for end in range(opening, len(text)):
        depth += (text[end] == '{') - (text[end] == '}')
        if depth == 0:
            return text[start:end + 1]
    raise AssertionError(name)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    source = args.source or root / 'dom/base/nsContentAreaDragDrop.cpp'
    error = (root / 'dom/bindings/ErrorResult.h').read_text()
    cleanup = body(error, '~TErrorResult()')
    check = body(error, 'void AssertReportedOrSuppressed()')
    policies = '\n'.join(body(error, 'struct ' + n) + ';' for n in
                         ['AssertAndSuppressCleanupPolicy', 'JustSuppressCleanupPolicy'])
    method = body(source.read_text(), 'DragDataProducer::GetNodeString(')
    harness = r'''
#include <string>
#include <cstdio>
#include <cstdlib>
int assertionFailures=0, suppressions=0, selections=0, strings=0;
#define MOZ_ASSERT(x) do { if (!(x)) ++assertionFailures; } while(0)
#define MOZ_ALWAYS_INLINE
namespace mozilla {
POLICIES
// Thread, JS-union allocation and DOM reference-counting are mocked. Cleanup
// policy/destructor/assertion and the entire production drag body are imported.
template<class CleanupPolicy> struct TErrorResult {
 bool failed=false, mMightHaveUnreportedJSException=false;
 enum {HasNothing}; int mUnionState=HasNothing;
 bool Failed(){return failed;}
 void AssertInOwningThread(){}
 void SuppressException(){failed=false;++suppressions;}
 void Throw(int){failed=true;}
 CHECK
 CLEANUP
};
using ErrorResult=TErrorResult<AssertAndSuppressCleanupPolicy>;
using IgnoredErrorResult=TErrorResult<JustSuppressCleanupPolicy>;
}
struct nsAString:std::string {using std::string::string; void Truncate(){clear();}};
struct nsIDocument;
struct nsINode {nsIDocument* doc; nsIDocument* OwnerDoc(){return doc;}};
using nsIContent=nsINode;
template<class T> struct Ptr {
 T* p; Ptr(T* q):p(q){} T* operator->(){return p;}
 T& operator*(){return *p;} operator bool(){return p!=nullptr;}
};
template<class T> using nsCOMPtr=Ptr<T>;
template<class T> using RefPtr=Ptr<T>;
struct nsRange {
 bool selectFails=false;
 template<class E> void SelectNode(nsINode&, E& error){++selections;if(selectFails)error.Throw(1);}
 void ToString(nsAString& out){++strings;out="selected title";}
};
struct nsIDocument {
 bool createFails=false; nsRange range;
 template<class E> nsRange* CreateRange(E& error){if(createFails){error.Throw(1);return nullptr;}return &range;}
};
struct DragDataProducer {static void GetNodeString(nsIContent*, nsAString&);};
void METHOD
int main(){
 for(int createFail=0;createFail<2;++createFail){
  for(int selectFail=0;selectFail<2;++selectFail){
   nsIDocument doc;doc.createFails=createFail;doc.range.selectFails=selectFail;
   nsINode node{&doc};nsAString out("stale title");
   int oldSelections=selections,oldStrings=strings,oldSuppressions=suppressions;
   DragDataProducer::GetNodeString(&node,out);
   if(selections-oldSelections!=!createFail || strings-oldStrings!=!createFail)return 20;
   if(out!=(createFail?"":"selected title"))return 21;
   if(suppressions-oldSuppressions!=1)return 22;
  }
 }
 if(assertionFailures){std::fprintf(stderr,"unhandled error assertions: %d\n",assertionFailures);return 41;}
 std::puts("PASS: 4 actual-body states, cleanup and output invariants");
}
'''
    for key, value in [('POLICIES', policies), ('CHECK', check),
                       ('CLEANUP', cleanup), ('METHOD', method)]:
        harness = harness.replace(key, value)
    with tempfile.TemporaryDirectory(prefix='bluefox-drag-cleanup-') as directory:
        cpp = Path(directory) / 'actual.cpp'
        exe = Path(directory) / 'actual'
        cpp.write_text(harness)
        subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror',
                        str(cpp), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    main()
