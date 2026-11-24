#!/usr/bin/env python3
"""Exercise the real HTML/SVG source-animation heuristic and SVG draw flags."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root=Path(__file__).resolve().parents[3]
source=(root/'dom/base/nsImageLoadingContent.cpp').read_text()
start=source.index('nsImageLoadingContent::PrepareNextRequest(')
end=source.index('\n}',start)+2
prepare=source[start:end]
source=(root/'layout/svg/nsSVGImageFrame.cpp').read_text()
flags=re.search(r'    uint32_t drawFlags = imgIContainer::FLAG_SYNC_DECODE_IF_FAST;\n    if \(mForceSyncDecoding\) \{\n      drawFlags \|= imgIContainer::FLAG_SYNC_DECODE;\n    }',source).group()
check=r'''
#include <cassert>
#include <cstdint>
struct TimeDuration {int value;static TimeDuration FromMilliseconds(int v){return {v};}};
int clockValue=1000;
struct TimeStamp {int value;static TimeStamp Now(){return {clockValue};}};
TimeDuration operator-(TimeStamp a,TimeStamp b){return {a.value-b.value};}
bool operator<(TimeDuration a,TimeDuration b){return a.value<b.value;}
struct gfxPrefs {static int ImageInferSrcAnimationThresholdMS(){return 100;}};
struct Frame {int kind;bool forced=false;explicit Frame(int k):kind(k){}};
struct nsImageFrame:Frame {nsImageFrame():Frame(0){}void SetForceSyncDecoding(bool v){forced=v;}};
struct nsSVGImageFrame:Frame {nsSVGImageFrame():Frame(1){}void SetForceSyncDecoding(bool v){forced=v;}};
struct Query {
 Frame* f;
 operator nsImageFrame*(){return f&&f->kind==0?static_cast<nsImageFrame*>(f):nullptr;}
 operator nsSVGImageFrame*(){return f&&f->kind==1?static_cast<nsSVGImageFrame*>(f):nullptr;}
};
Query do_QueryFrame(Frame* f){return {f};}
struct imgRequestProxy {bool sized;};
template<class T>using RefPtr=T*;
enum ImageLoadType {Normal};
struct nsImageLoadingContent {
 Frame* primary=nullptr;
 TimeStamp mMostRecentRequestChange{0};
 imgRequestProxy current{false},pending{true};
 RefPtr<imgRequestProxy> mCurrentRequest=&current,mPendingRequest=&pending;
 Frame* GetOurPrimaryFrame(){return primary;}
 bool HaveSize(imgRequestProxy* p){return p&&p->sized;}
 RefPtr<imgRequestProxy>& PrepareCurrentRequest(ImageLoadType){return mCurrentRequest;}
 RefPtr<imgRequestProxy>& PreparePendingRequest(ImageLoadType){return mPendingRequest;}
 RefPtr<imgRequestProxy>& PrepareNextRequest(ImageLoadType);
};
RefPtr<imgRequestProxy>&
'''+prepare+r'''
struct imgIContainer {enum {FLAG_SYNC_DECODE_IF_FAST=1,FLAG_SYNC_DECODE=2};};
uint32_t flagsFor(bool mForceSyncDecoding) {
'''+flags+r'''
 return drawFlags;
}
int main() {
 nsImageFrame html;nsSVGImageFrame svg;
 for(Frame* f:{static_cast<Frame*>(&html),static_cast<Frame*>(&svg)}) {
  nsImageLoadingContent content;content.primary=f;
  content.mMostRecentRequestChange={800};clockValue=1000;
  assert(content.PrepareNextRequest(Normal)==&content.current && !f->forced);
  assert(content.mMostRecentRequestChange.value==1000);
  clockValue=1050;content.current.sized=true;
  assert(content.PrepareNextRequest(Normal)==&content.pending && f->forced);
  clockValue=1150;content.PrepareNextRequest(Normal);
  assert(!f->forced); // Exactly the threshold is not a rapid replacement.
 }
 nsImageLoadingContent absent;absent.mMostRecentRequestChange={321};
 absent.PrepareNextRequest(Normal);assert(absent.mMostRecentRequestChange.value==321);
 assert(flagsFor(false)==imgIContainer::FLAG_SYNC_DECODE_IF_FAST);
 assert(flagsFor(true)==(imgIContainer::FLAG_SYNC_DECODE_IF_FAST|imgIContainer::FLAG_SYNC_DECODE));
}
'''
# initializer_list is needed only by the fixture's two-frame loop.
check='#include <initializer_list>\n'+check
with tempfile.TemporaryDirectory(prefix='svg-image-decode-')as temp:
    cpp=Path(temp)/'check.cpp';exe=Path(temp)/'check';cpp.write_text(check)
    subprocess.run([os.environ.get('CXX','c++'),'-std=c++14','-Wall','-Wextra',
                    '-Werror',str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
print('PASS: real HTML/SVG rapid replacement heuristic, exact threshold, request selection and conditional SVG sync flags')
