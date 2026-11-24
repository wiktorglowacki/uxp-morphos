#!/usr/bin/env python3
"""Exercise actual clipboard constructor/cache and paste dispatch bodies.

The native clipboard, principal and DOM event services are bounded adapters.
The registered browser test separately exercises the real editor commands.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def body(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 1
    cursor = opening + 1
    while depth:
        depth += (source[cursor] == '{') - (source[cursor] == '}')
        cursor += 1
    return source[start:cursor]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=ROOT)
    args = parser.parse_args()
    source = (args.source_root / 'dom/events/DataTransfer.cpp').read_text()
    constructor = body(source, 'DataTransfer::DataTransfer(nsISupports* aParent, EventMessage')
    cache = body(source, 'DataTransfer::CacheExternalClipboardFormats(')
    copy = (args.source_root / 'dom/base/nsCopySupport.cpp').read_text()
    start = copy.index('nsCopySupport::FireClipboardEvent(')
    # Keep the actual event normalization, dispatch and post-paste cleanup;
    # selection discovery and copy/cut transfer services are outside this probe.
    normal_start = copy.index('  EventMessage originalEventMessage', start) if '  EventMessage originalEventMessage' in copy[start:] else -1
    normalization = copy[normal_start:copy.index('  nsCOMPtr<nsIPresShell>', normal_start)] if normal_start >= 0 else ''
    dispatch = copy[copy.index('  bool doDefault = true;', start):copy.index('  // Update the presentation', start)]
    editor = (args.source_root / 'editor/libeditor/HTMLEditorDataTransfer.cpp').read_text()
    editor_body = body(editor, 'HTMLEditor::PasteNoFormatting(')
    editor_guard = editor_body[editor_body.index('  if (!FireClipboardEvent('):editor_body.index('\n  ForceCompositionEnd();')]
    code = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#define NS_ASSERTION(value, message) check(value, message)
using nsresult = int;
constexpr int NS_OK = 0;
enum EventMessage {eCut, eCopy, ePaste, ePasteNoFormatting, eDragStart,
 eDragDropEventFirst = 20, eDragDropEventLast = 30};
struct nsISupports {};
struct nsIPrincipal {};
struct nsIDragService {static constexpr int DRAGDROP_ACTION_NONE=0, DRAGDROP_ACTION_UNINITIALIZED=1;};
static void check(bool ok, const char* msg){if(!ok){std::fprintf(stderr,"FAIL: %s\n",msg);std::exit(1);}}
template<class T> struct Handle {
 T* p=nullptr; Handle(){} Handle(T* v):p(v){} T* operator->()const{return p;}
 operator T*()const{return p;} Handle& operator=(T* v){p=v;return *this;}
};
template<class T> using nsCOMPtr=Handle<T>;
template<class T> using RefPtr=Handle<T>;
static constexpr const char *kCustomTypesMime="custom", *kFileMime="file", *kHTMLMime="html",
 *kRTFMime="rtf", *kURLMime="url", *kURLDataMime="url-data", *kUnicodeMime="unicode", *kPNGImageMime="png";
static const char* allFormats[]={kCustomTypesMime,kFileMime,kHTMLMime,kRTFMime,kURLMime,kURLDataMime,kUnicodeMime,kPNGImageMime};
struct nsIClipboard {
 unsigned mask=255;int queries=0;
 void HasDataMatchingFlavors(const char** formats,unsigned n,int,bool* result){
  check(n==1,"native clipboard probe queries one flavor");queries++;
  auto i=std::find(std::begin(allFormats),std::end(allFormats),formats[0]);
  check(i!=std::end(allFormats),"recognized format");*result=mask&(1u<<(i-std::begin(allFormats)));
 }
};
static nsIClipboard clipboard;
static bool servicePresent=true, child=false, cancel=false, clipboardEvents=true;
static nsIClipboard* do_GetService(const char*){return servicePresent?&clipboard:nullptr;}
static bool XRE_IsContentProcess(){return child;}
namespace mozilla {template<class T, size_t N> constexpr size_t ArrayLength(T(&)[N]){return N;}}
struct nsContentUtils {static nsIPrincipal* GetSystemPrincipal(){static nsIPrincipal p;return &p;}};
struct DataTransfer;
struct DataTransferItemList {DataTransferItemList(DataTransfer*,bool){}};
struct DataTransfer {
 nsISupports* mParent;int mDropEffect,mEffectAllowed;EventMessage mEventMessage;
 bool mCursorState,mReadOnly,mIsExternal,mUserCancelled,mIsCrossDomainSubFrameDrop;
 int mClipboardType,mDragImageX,mDragImageY;DataTransferItemList* mItems;
 std::vector<std::string> formats;
 DataTransfer(nsISupports*,EventMessage,bool,int32_t);
 void CacheExternalClipboardFormats(CACHE_ARGUMENT);
 void CacheExternalDragFormats(){}
 nsresult CacheExternalData(const char* f,uint32_t,nsIPrincipal*,bool){formats.push_back(f);return NS_OK;}
 void FillInExternalCustomTypes(uint32_t,nsIPrincipal*){formats.push_back(kCustomTypesMime);}
 void ClearAll(){formats.clear();}void SetReadOnly(){mReadOnly=true;}
 ~DataTransfer(){delete mItems;}
};
CONSTRUCTOR
void CACHE_BODY
enum nsEventStatus {nsEventStatus_eIgnore,nsEventStatus_eConsumeNoDefault};
struct InternalClipboardEvent {
 bool trusted;EventMessage message;RefPtr<DataTransfer> mClipboardData;
 InternalClipboardEvent(bool t,EventMessage m):trusted(t),message(m){}
};
struct Preferences {static bool GetBool(const char*,bool){return clipboardEvents;}};
static std::vector<std::string> observed;
static EventMessage observedEvent;
static DataTransfer* saved=nullptr;
struct EventDispatcher {
 static void Dispatch(void*,void*,InternalClipboardEvent* e,void*,nsEventStatus* status){
  observed=e->mClipboardData->formats;observedEvent=e->message;saved=e->mClipboardData;
  *status=cancel?nsEventStatus_eConsumeNoDefault:nsEventStatus_eIgnore;
 }
};
struct Document {nsISupports* GetScopeObject(){return nullptr;}};
struct Shell {void* GetPresContext(){return nullptr;}};
static bool DispatchClipboard(EventMessage aEventMessage,int32_t aClipboardType,bool* aActionTaken){
 NORMALIZATION
 Document storage;Document* doc=&storage;Shell shell;Shell* presShell=&shell;void* content=nullptr;bool chromeShell=false;
 DISPATCH
 return false;
}
static int insertions=0;
static bool FireClipboardEvent(EventMessage e,int32_t kind){bool taken=false;return DispatchClipboard(e,kind,&taken);}
static nsresult PasteNoFormatting(int32_t aSelectionType){
 EDITOR_GUARD
 insertions++;return NS_OK;
}
int main(){
 for(unsigned mask=0;mask<256;mask++)for(bool isChild:{false,true}){
  clipboard.mask=mask;child=isChild;servicePresent=true;
  DataTransfer plain(nullptr,ePasteNoFormatting,true,0);
  check(plain.mEventMessage==ePaste,"internal plain-paste message normalizes to ordinary DOM paste");
  std::vector<std::string> expected;if(mask&64)expected.push_back(kUnicodeMime);
  check(plain.formats==expected,"plain paste exposes only available Unicode text, never HTML/files/custom data");
  DataTransfer normal(nullptr,ePaste,true,0);
  check((std::find(normal.formats.begin(),normal.formats.end(),kHTMLMime)!=normal.formats.end())==bool(mask&4),"ordinary paste retains HTML");
  check((std::find(normal.formats.begin(),normal.formats.end(),kFileMime)!=normal.formats.end())==bool((mask&2)&&!isChild),"ordinary file behavior preserved");
 }
 clipboard.mask=255;child=false;
 for(bool cancelled:{false,true}){
  cancel=cancelled;insertions=0;observed.clear();saved=nullptr;
  check(PasteNoFormatting(0)==NS_OK,"editor plain paste succeeds or is cancelled");
  check(observedEvent==ePaste,"dispatch uses ordinary paste DOM event");
  check(observed==std::vector<std::string>{kUnicodeMime},"editor path hides rich clipboard formats");
  check(saved&&saved->formats.empty()&&saved->mReadOnly,"paste data cleared and readonly after handler");
  check(insertions==int(!cancelled),"cancelled paste does not continue insertion");delete saved;
 }
 servicePresent=false;DataTransfer absent(nullptr,ePasteNoFormatting,true,0);check(absent.formats.empty(),"missing clipboard service is safe");
 servicePresent=true;DataTransfer invalid(nullptr,ePasteNoFormatting,true,-1);check(invalid.formats.empty(),"invalid clipboard kind is safe");
 for(auto event:{eCut,eCopy,eDragStart}){DataTransfer writable(nullptr,event,false,0);check(!writable.mReadOnly&&writable.formats.empty(),"copy/cut/drag remain writable");}
 std::puts("PASS: actual clipboard constructor/cache 512 flavor/process states and editor dispatch/cancel/lifetime controls");
}
'''
    replacements = {
        'CACHE_ARGUMENT': 'bool aPlainTextOnly' if 'bool aPlainTextOnly' in cache else '',
        'CONSTRUCTOR': constructor, 'CACHE_BODY': cache,
        'NORMALIZATION': normalization, 'DISPATCH': dispatch, 'EDITOR_GUARD': editor_guard,
    }
    for key, value in replacements.items():
        code = code.replace(key, value)
    with tempfile.TemporaryDirectory(prefix='bluefox-plaintext-paste-') as directory:
        cpp = Path(directory) / 'probe.cpp'
        cpp.write_text(code)
        binary = Path(directory) / 'probe'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(cpp), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
