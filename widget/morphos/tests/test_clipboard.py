#!/usr/bin/env python3
"""Compile the actual MorphOS clipboard/base methods against SDK/XPCOM doubles."""
from pathlib import Path
import argparse
import re
import subprocess
import tempfile

platform = Path(__file__).resolve().parents[3]
widget = platform / 'widget'
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--sdk-check', action='store_true', help='also compile native SDK call sites')
args = parser.parse_args()


def without_includes(source):
    return re.sub(r'^#include[^\n]*\n', '', source, flags=re.M)


PRELUDE = r'''
#include <cassert>
#include <codecvt>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <locale>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <vector>
using nsresult = int;
const int NS_OK=0, NS_ERROR_FAILURE=1, NS_ERROR_NULL_POINTER=2;
const int NS_ERROR_NOT_AVAILABLE=3, NS_ERROR_OUT_OF_MEMORY=4;
#define NS_IMETHOD virtual nsresult
#define NS_IMETHODIMP nsresult
#define NS_DECL_ISUPPORTS
#define NS_DECL_ISUPPORTS_INHERITED
#define NS_IMPL_ISUPPORTS(...)
#define NS_IMPL_ISUPPORTS_INHERITED0(...)
#define NS_ASSERTION(...)
#define NS_FAILED(rv) ((rv)!=NS_OK)
#define NS_SUCCEEDED(rv) ((rv)==NS_OK)
constexpr int kNotFound=-1;
constexpr char kUnicodeMime[]="text/unicode", kTextMime[]="text/plain", kHTMLMime[]="text/html";
constexpr char kPNGImageMime[]="image/png", kJPEGImageMime[]="image/jpeg", kJPGImageMime[]="image/jpg";
constexpr char kNativeImageMime[]="application/x-moz-nativeimage";
namespace mozilla {
template<class T> using UniquePtr = std::unique_ptr<T>;
template<class T> UniquePtr<T> MakeUniqueFallible(size_t n) {
  return UniquePtr<T>(new (std::nothrow) typename std::remove_extent<T>::type[n]);
}
namespace gfx {
struct IntSize { int32_t width=0, height=0; };
enum class SurfaceFormat { B8G8R8A8, A8R8G8B8, B8G8R8X8, X8R8G8B8, R8G8B8A8, R8G8B8X8 };
struct DataSourceSurface {
  enum class MapType { READ };
  struct MappedSurface { uint8_t* mData=nullptr; int32_t mStride=0; };
  IntSize GetSize() const { return {0,0}; }
  bool Map(MapType, MappedSurface*) { return false; }
  void Unmap() {}
  SurfaceFormat GetFormat() const { return SurfaceFormat::B8G8R8A8; }
};
struct SourceSurface { DataSourceSurface* GetDataSurface() { return nullptr; } };
}
}
template<class T> struct RefPtr {
  T* p=nullptr;
  RefPtr()=default;
  RefPtr(T* q):p(q){}
  T* operator->() const { return p; }
  operator bool() const { return p!=nullptr; }
};
struct nsCaseInsensitiveCStringComparator {};
struct nsCString {
  std::string value;
  nsCString()=default;
  nsCString(const char* s):value(s){}
  void Assign(const char* p,size_t n) { value.assign(p,n); }
  uint32_t Length() const { return value.size(); }
  bool IsEmpty() const { return value.empty(); }
  int FindChar(char c) const { auto n=value.find(c); return n==std::string::npos ? -1 : int(n); }
  bool EqualsLiteral(const char* p) const { return value==p; }
  bool Equals(const char* p,nsCaseInsensitiveCStringComparator) const { return !strcasecmp(value.c_str(),p); }
  const char* get() const { return value.c_str(); }
};
using nsAutoCString=nsCString;
using nsACString=nsCString;
struct nsAutoString {
  std::u16string value;
  uint32_t Length() const { return value.size(); }
  const char16_t* get() const { return value.c_str(); }
};
static std::wstring_convert<std::codecvt_utf8_utf16<char16_t>,char16_t> codec;
static void CopyUTF16toUTF8(const nsAutoString& s,nsCString& d) { d.value=codec.to_bytes(s.value); }
static bool IsUTF8(const nsCString& s,bool) {
  try { codec.from_bytes(s.value); return true; } catch (...) { return false; }
}
struct NS_ConvertUTF8toUTF16 : nsAutoString {
  explicit NS_ConvertUTF8toUTF16(const nsCString& s) { value=codec.from_bytes(s.value); }
};
static nsAutoString EmptyString() { return {}; }
struct nsISupports { virtual ~nsISupports()=default; };
struct Query { nsISupports* p; };
template<class T> struct nsCOMPtr {
  T* p=nullptr;
  nsCOMPtr()=default;
  nsCOMPtr(T* q):p(q){}
  nsCOMPtr(Query q):p(dynamic_cast<T*>(q.p)){}
  nsCOMPtr& operator=(T* q) { p=q; return *this; }
  T* operator->() const { return p; }
  operator T*() const { return p; }
  void forget(T** out) { *out=p; p=nullptr; }
};
template<class T> T** getter_AddRefs(nsCOMPtr<T>& p) { p=nullptr; return &p.p; }
template<class T> Query do_QueryInterface(nsCOMPtr<T> p) { return {p.p}; }
static Query do_CreateInstance(const char*) { return {nullptr}; }
struct nsIInputStream : nsISupports {};
struct nsISupportsInterfacePointer : nsISupports {
  nsresult GetData(nsISupports** out) { *out=nullptr; return NS_ERROR_FAILURE; }
};
struct imgIContainer : nsISupports {
  enum { FRAME_CURRENT=0, FLAG_NONE=0, FLAG_SYNC_DECODE=1 };
  mozilla::gfx::SourceSurface* GetFrame(uint32_t, uint32_t) { return nullptr; }
};
struct imgIEncoder : nsISupports {
  enum { INPUT_FORMAT_RGBA=1 };
  nsresult InitFromData(const uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, const nsAutoString&) {
    return NS_ERROR_FAILURE;
  }
};
struct nsISupportsCString : nsISupports {
  nsCString data;
  explicit nsISupportsCString(const char* s=""):data(s){}
  nsresult GetData(nsCString& s) { s=data; return NS_OK; }
};
struct nsISupportsString : nsISupports {
  nsAutoString data;
  explicit nsISupportsString(const std::u16string& s) { data.value=s; }
  nsresult GetData(nsAutoString& s) { s=data; return NS_OK; }
};
struct nsIArray {
  std::vector<nsISupports*> data;
  nsresult GetLength(uint32_t* n) { *n=data.size(); return NS_OK; }
};
static Query do_QueryElementAt(nsCOMPtr<nsIArray> a,uint32_t n) { return {a->data.at(n)}; }
struct nsITransferable : nsISupports {
  std::vector<std::string> imports;
  std::map<std::string,std::pair<nsISupports*,uint32_t>> data;
  int failSet=0,failFlavors=0;
  std::function<void()> provide;
  nsresult GetTransferData(const char* name,nsISupports** out,uint32_t* length) {
    if(provide) { auto callback=provide; provide=nullptr; callback(); }
    auto p=data.find(name); if(p==data.end()) return NS_ERROR_FAILURE;
    *out=p->second.first; *length=p->second.second;
    return *length ? NS_OK : NS_ERROR_FAILURE;
  }
  nsresult SetTransferData(const char* name,nsISupports* p,uint32_t length) {
    if(failSet) return NS_ERROR_FAILURE;
    data[name]={p,length}; return NS_OK;
  }
  nsresult FlavorsTransferableCanImport(nsIArray** out) {
    if(failFlavors) return NS_ERROR_FAILURE;
    auto* a=new nsIArray;
    for(auto& s:imports) a->data.push_back(new nsISupportsCString(s.c_str()));
    *out=a; return NS_OK;
  }
  nsresult FlavorsTransferableCanExport(nsIArray** out) {
    auto* a=new nsIArray;
    for(auto& s:data) a->data.push_back(new nsISupportsCString(s.first.c_str()));
    *out=a; return NS_OK;
  }
};
struct nsIClipboardOwner {
  int losses=0;
  std::function<void()> onLoss;
  void LosingOwnership(nsITransferable*) { losses++; if(onLoss) onLoss(); }
};
#define NS_DECL_NSICLIPBOARD \
  virtual nsresult SetData(nsITransferable*,nsIClipboardOwner*,int32_t); \
  virtual nsresult GetData(nsITransferable*,int32_t); \
  virtual nsresult EmptyClipboard(int32_t); \
  virtual nsresult HasDataMatchingFlavors(const char**,uint32_t,int32_t,bool*); \
  virtual nsresult SupportsSelectionClipboard(bool*); \
  virtual nsresult SupportsFindClipboard(bool*);
struct nsIClipboard { static const int kGlobalClipboard=1,kSelectionClipboard=0,kFindClipboard=2; };
namespace nsPrimitiveHelpers {
static bool failAlloc=false;
static void CreatePrimitiveForData(const char* flavor,const void* p,uint32_t n,nsISupports** out) {
  if(failAlloc) return;
  if(!strcmp(flavor,kTextMime)) {
    auto* s=new nsISupportsCString; s->data.Assign((const char*)p,n); *out=s;
  } else *out=new nsISupportsString(std::u16string((const char16_t*)p,n/2));
}
}
using ULONG=uint32_t; using LONG=int32_t; using IPTR=uintptr_t; using APTR=void*;
struct Library { uint16_t lib_Version=53; };
struct TagItem { ULONG ti_Tag; IPTR ti_Data; };
enum { CLP_Charset=1,CLP_Format,CLP_ReadError,CLP_SizeUnterminated,CLP_SecondaryData,
       CLP_Width,CLP_Height,CLP_Size,CLP_Data };
enum { TAG_DONE=0,MIBENUM_UTF_8=106,CLIPTYPE_TEXT=1,CLIPTYPE_IMAGE=2,CLIPPIXFMT_ARGB32=1 };
#define CLIPTXTFMT_PLAIN 0
#define CLIPTXTFMT_HTML 1
static Library lib;
static bool available=true,failRead=false,failWrite=false,errorBuffer=false,nativeText=true,zeroBuffer=false;
static std::string nativePlain,nativeHTML;
static int opens=0,closes=0,allocs=0,frees=0,writes=0;
static IPTR tag(TagItem* t,ULONG key) { for(;t->ti_Tag;t++) if(t->ti_Tag==key) return t->ti_Data; return 0; }
static Library* OpenLibrary(const char* name,int version) {
  assert(!strcmp(name,"clipboard.library") && version==52);
  if(!available) return nullptr; opens++; return &lib;
}
static void CloseLibrary(Library* p) { assert(p==&lib); closes++; }
static void* MockRead(Library* p,TagItem* t) {
  assert(p==&lib && tag(t,CLP_Charset)==106);
  *(LONG*)tag(t,CLP_ReadError)=0;
  if(failRead || !nativeText) return nullptr;
  auto& s=tag(t,CLP_Format)==CLIPTXTFMT_HTML ? nativeHTML : nativePlain;
  if(s.empty() && !zeroBuffer) return nullptr;
  char* result=(char*)malloc(s.size()+1); memcpy(result,s.c_str(),s.size()+1); allocs++;
  *(LONG*)tag(t,CLP_SizeUnterminated)=s.size();
  if(errorBuffer) *(LONG*)tag(t,CLP_ReadError)=-1;
  return result;
}
static void MockFree(Library* p,const void* text) { assert(p==&lib); free((void*)text); frees++; }
static LONG MockWrite(Library* p,const void* text,TagItem* t) {
  assert(p==&lib && tag(t,CLP_Charset)==106); writes++;
  if(failWrite) return -1;
  assert(text && *(const char*)text);
  nativePlain=(const char*)text;
  nativeHTML=tag(t,CLP_Format)==CLIPTXTFMT_HTML ? (const char*)tag(t,CLP_SecondaryData) : "";
  nativeText=true; return 0;
}
static LONG MockWriteImage(Library* p,TagItem*) { assert(p==&lib); return -1; }
static APTR MockReadImage(Library* p,TagItem*) { assert(p==&lib); return nullptr; }
static LONG MockType(Library* p,ULONG unit) { assert(p==&lib && unit==0); return nativeText ? 1 : 0; }
#define ReadClipTextA(tags) MockRead(clipboardBase,tags)
#define FreeClipText(text) MockFree(clipboardBase,text)
#define WriteClipTextA(text,tags) MockWrite(clipboardBase,text,tags)
#define WriteClipImageA(tags) MockWriteImage(clipboardBase,tags)
#define ReadClipImageA(tags) MockReadImage(clipboardBase,tags)
#define GetClipType(unit) MockType(clipboardBase,unit)
'''

MAIN = r'''
struct TestClipboard : nsClipboard {
  ~TestClipboard()=default;
  using nsClipboard::HasDataMatchingFlavors;
  using nsClipboard::SupportsSelectionClipboard;
  using nsClipboard::SupportsFindClipboard;
};
static int checks=0;
#define CHECK(x) do { checks++; if(!(x)) { std::cerr << "check failed line " << __LINE__ << ": " << #x << '\n'; return 1; } } while(0)
static void unicode(nsITransferable& t,const char* name,const std::u16string& value) {
  t.data[name]={new nsISupportsString(value),uint32_t(value.size()*2)};
}
static std::u16string result(nsITransferable& t,const char* name) {
  return dynamic_cast<nsISupportsString*>(t.data.at(name).first)->data.value;
}
static bool has(TestClipboard& c,const char* name) {
  bool found=false; assert(c.HasDataMatchingFlavors(&name,1,1,&found)==NS_OK); return found;
}
int main() {
  TestClipboard c;
  nsITransferable source;
  const std::u16string text=u"line one\nGr\u00fc\u00dfe \u6f22\u5b57 \U0001f534";
  unicode(source,kUnicodeMime,text);
  nsIClipboardOwner owner;
  CHECK(c.SetData(&source,&owner,1)==NS_OK);
  CHECK(nativePlain==codec.to_bytes(text));
#ifdef OLD_NEGATIVE
  return 0;
#endif
  CHECK(owner.losses==1);
  CHECK(nativeHTML.empty());
  CHECK(has(c,kUnicodeMime) && has(c,kTextMime));
  CHECK(!has(c,kHTMLMime) && !has(c,"application/x-private"));
  nsITransferable dest; dest.imports={kUnicodeMime};
  CHECK(c.GetData(&dest,1)==NS_OK && result(dest,kUnicodeMime)==text);
  CHECK(dest.data[kUnicodeMime].second==text.size()*2);
  nativePlain="external\n\xf0\x9f\x94\xb4";
  dest.data.clear(); CHECK(c.GetData(&dest,1)==NS_OK);
  CHECK(result(dest,kUnicodeMime)==u"external\n\U0001f534");
  CHECK(c.SetData(&source,&owner,1)==NS_OK && nativePlain==codec.to_bytes(text));
  CHECK(owner.losses==2);
  source.data["application/x-private"]={new nsISupportsCString("secret"),6};
  nsITransferable privateDest; privateDest.imports={"application/x-private"};
  CHECK(c.GetData(&privateDest,1)==NS_ERROR_FAILURE && privateDest.data.empty());
  unicode(source,kHTMLMime,u"<b>Gr\u00fc\u00dfe \U0001f534</b>");
  CHECK(c.SetData(&source,nullptr,1)==NS_OK && !nativeHTML.empty());
  CHECK(has(c,kHTMLMime));
  nsITransferable rich; rich.imports={kHTMLMime,kUnicodeMime};
  CHECK(c.GetData(&rich,1)==NS_OK && result(rich,kHTMLMime)==u"<b>Gr\u00fc\u00dfe \U0001f534</b>");
  nativeHTML.clear(); rich.data.clear();
  CHECK(c.GetData(&rich,1)==NS_OK && result(rich,kUnicodeMime)==text);
  nsITransferable bytes; bytes.data[kTextMime]={new nsISupportsCString("UTF-8 \xf0\x9f\x94\xb4"),10};
  CHECK(c.SetData(&bytes,nullptr,1)==NS_OK && nativeHTML.empty());
  nsITransferable byteDest; byteDest.imports={kTextMime};
  CHECK(c.GetData(&byteDest,1)==NS_OK && byteDest.data[kTextMime].second==10);
  CHECK(dynamic_cast<nsISupportsCString*>(byteDest.data[kTextMime].first)->data.value==nativePlain);
  auto previous=nativePlain; int before=writes;
  nsITransferable empty; unicode(empty,kUnicodeMime,u"");
  CHECK(c.SetData(&empty,nullptr,1)==NS_ERROR_FAILURE && writes==before && nativePlain==previous);
  nsITransferable binary; unicode(binary,kUnicodeMime,std::u16string(u"a\0b",3));
  CHECK(c.SetData(&binary,nullptr,1)==NS_ERROR_FAILURE && writes==before && nativePlain==previous);
  nsITransferable bad; bad.data[kTextMime]={new nsISupportsCString("\xff"),1};
  CHECK(c.SetData(&bad,nullptr,1)==NS_ERROR_FAILURE && nativePlain==previous);
  source.data[kUnicodeMime].second=1;
  CHECK(c.SetData(&source,nullptr,1)==NS_ERROR_FAILURE && nativePlain==previous);
  source.data[kUnicodeMime].second=text.size()*2;
  CHECK(c.EmptyClipboard(1)==NS_OK && nativePlain==previous);
  failWrite=true; CHECK(c.SetData(&source,&owner,1)==NS_ERROR_FAILURE && nativePlain==previous);
  failWrite=false;
  CHECK(c.SetData(&source,&owner,1)==NS_OK);
  available=false;
  CHECK(c.SetData(&source,nullptr,1)==NS_ERROR_NOT_AVAILABLE);
  CHECK(c.GetData(&dest,1)==NS_ERROR_NOT_AVAILABLE);
  bool found=true; const char* name=kUnicodeMime;
  CHECK(c.HasDataMatchingFlavors(&name,1,1,&found)==NS_ERROR_NOT_AVAILABLE && !found);
  available=true; failRead=true;
  CHECK(c.GetData(&dest,1)==NS_ERROR_FAILURE && !has(c,kUnicodeMime));
  failRead=false; errorBuffer=true; before=frees;
  CHECK(c.GetData(&dest,1)==NS_ERROR_FAILURE && frees>before);
  errorBuffer=false; nativePlain=std::string("a\0b",3);
  CHECK(c.GetData(&dest,1)==NS_ERROR_FAILURE && !has(c,kUnicodeMime));
  nativePlain="\xff"; CHECK(c.GetData(&dest,1)==NS_ERROR_FAILURE);
  nativePlain.clear(); nativeHTML.clear();
  CHECK(!has(c,kUnicodeMime) && !has(c,kHTMLMime));
  CHECK(c.GetData(&dest,1)==NS_ERROR_FAILURE);
  zeroBuffer=true; before=frees;
  CHECK(c.GetData(&dest,1)==NS_ERROR_FAILURE && frees>before);
  CHECK(!has(c,kUnicodeMime) && allocs==frees);
  zeroBuffer=false;
  nativeText=false; nativePlain="not text";
  CHECK(!has(c,kUnicodeMime) && c.GetData(&dest,1)==NS_ERROR_FAILURE);
  nativeText=true; nativePlain="external";
  nsPrimitiveHelpers::failAlloc=true;
  CHECK(c.GetData(&dest,1)==NS_ERROR_OUT_OF_MEMORY);
  nsPrimitiveHelpers::failAlloc=false; dest.failSet=1;
  CHECK(c.GetData(&dest,1)==NS_ERROR_FAILURE);
  dest.failSet=0; dest.failFlavors=1;
  CHECK(c.GetData(&dest,1)==NS_ERROR_FAILURE);
  CHECK(c.SetData(nullptr,nullptr,1)==NS_ERROR_NULL_POINTER);
  CHECK(c.GetData(nullptr,1)!=NS_OK);
  CHECK(c.SetData(&source,nullptr,0)==NS_ERROR_FAILURE);
  CHECK(c.GetData(&dest,0)==NS_ERROR_FAILURE);
  CHECK(c.HasDataMatchingFlavors(nullptr,1,1,&found)==NS_ERROR_NULL_POINTER);
  CHECK(c.HasDataMatchingFlavors(&name,1,1,nullptr)==NS_ERROR_NULL_POINTER);
  CHECK(c.HasDataMatchingFlavors(nullptr,0,1,&found)==NS_OK && !found);
  CHECK(c.HasDataMatchingFlavors(&name,1,0,&found)==NS_OK && !found);
  CHECK(c.SupportsSelectionClipboard(&found)==NS_OK && !found);
  CHECK(c.SupportsFindClipboard(&found)==NS_OK && !found);
  CHECK(c.SupportsSelectionClipboard(nullptr)==NS_ERROR_NULL_POINTER);
  CHECK(c.SupportsFindClipboard(nullptr)==NS_ERROR_NULL_POINTER);
  const char* mixed[]={nullptr,"application/x-private",kUnicodeMime};
  CHECK(c.HasDataMatchingFlavors(mixed,3,1,&found)==NS_OK && found);
  CHECK(opens==closes && allocs==frees);
  source.provide=[&]() { assert(c.SetData(&bytes,nullptr,1)==NS_OK); };
  CHECK(c.SetData(&source,nullptr,1)==NS_OK && nativePlain==codec.to_bytes(text));
  owner.onLoss=[&]() { assert(c.SetData(&bytes,nullptr,1)==NS_OK); };
  CHECK(c.SetData(&source,&owner,1)==NS_OK && nativePlain=="UTF-8 \xf0\x9f\x94\xb4");
  owner.onLoss=nullptr;
  { TestClipboard quitting; CHECK(quitting.SetData(&source,nullptr,1)==NS_OK); }
  CHECK(nativePlain==codec.to_bytes(text));
  CHECK(opens==closes && allocs==frees);
  std::cout << "MORPHOS-CLIPBOARD-HOST:PASS " << checks << " checks; balanced library/buffer lifetimes\n";
}
'''


def run(source, header, directory, old=False):
    text = PRELUDE
    text += without_includes((widget / 'nsBaseClipboard.h').read_text())
    text += without_includes((widget / 'nsBaseClipboard.cpp').read_text())
    text += without_includes(header) + without_includes(source) + MAIN
    path = directory / ('old.cpp' if old else 'fixed.cpp')
    path.write_text(text)
    executable = path.with_suffix('')
    subprocess.run(['c++', '-std=c++14', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    '-Wno-unused-parameter', '-Wno-misleading-indentation',
                    *( ['-DOLD_NEGATIVE'] if old else []), str(path), '-o', str(executable)], check=True)
    return subprocess.run([str(executable)], capture_output=True, text=True)


with tempfile.TemporaryDirectory(prefix='morphos-clipboard-host-') as tmp:
    directory = Path(tmp)
    source = (widget / 'morphos/nsClipboard.cpp').read_text()
    if args.sdk_check:
        start = source.index('class AutoClipboardLibrary')
        library = source[start:source.index('// clipboard.library accepts', start)]
        start = source.index('  struct TagItem tags[]', source.index('nsClipboard::SetNativeClipboardData('))
        write = source[start:source.index('\n}', start)]
        write = write.replace('plain.get()', 'plain').replace('html.get()', 'html')
        text = '''#include <libraries/charsets.h>
#include <libraries/clipboard.h>
#include <proto/exec.h>
#define CLIPBOARD_BASE_NAME clipboardBase
#include <ppcinline/clipboard.h>
#define NS_OK 0
#define NS_ERROR_FAILURE 1
'''
        text += library + 'int test(bool haveHTML,const char* plain,const char* html,Library* clipboardBase) {\n' + write + '\n}\n'
        sdk = directory / 'sdk.cpp'
        sdk.write_text(text)
        compiler = platform.parents[2] / 'toolchain/.pkg/gg/bin/ppc-morphos-g++'
        subprocess.run([str(compiler), '-noixemul', '-D_NO_PPCINLINE', '-std=c++11',
                        '-Wall', '-Wextra', '-Werror', '-c', str(sdk), '-o', str(directory / 'sdk.o')], check=True)
        print('MORPHOS-CLIPBOARD-SDK:PASS actual library lifetime and native write call')
    fixed = run(source,
                (widget / 'morphos/nsClipboard.h').read_text(), directory)
    print(fixed.stdout, end='')
    if fixed.returncode:
        raise SystemExit(fixed.stderr)
    baseline = '665c5fc95ea0a4e2bf67dfb4c6533e51ddd91a70'
    has_baseline = subprocess.run(
        ['git', 'cat-file', '-e', baseline + ':widget/morphos/nsClipboard.cpp'],
        cwd=platform, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
    ).returncode == 0
    if has_baseline:
        old_source = subprocess.check_output(['git', 'show', baseline + ':widget/morphos/nsClipboard.cpp'], cwd=platform, text=True)
        old_header = subprocess.check_output(['git', 'show', baseline + ':widget/morphos/nsClipboard.h'], cwd=platform, text=True)
        old = run(old_source, old_header, directory, old=True)
        if old.returncode == 0 or 'nativePlain==codec.to_bytes(text)' not in old.stderr:
            raise SystemExit('Old in-process source did not fail the native write control: ' + old.stdout + old.stderr)
        print('MORPHOS-CLIPBOARD-OLD: expected native-write negative')
    else:
        print('MORPHOS-CLIPBOARD-OLD: skipped (baseline commit not in clone)')
