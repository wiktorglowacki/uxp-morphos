#!/usr/bin/env python3
"""Run the actual shared File helper with bounded file/Promise adapters.

Native filesystem, generated bindings and destruction require separate checks.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def helper(source):
    start = source.index('static already_AddRefed<Promise>\nCreateChromeFile(')
    end = source.index('/* static */', start)
    return source[start:end]


def body(source, entry):
    start = source.index('{', source.index(entry))
    depth = 0
    for end in range(start, len(source)):
        depth += (source[end] == '{') - (source[end] == '}')
        if not depth:
            return source[start:end + 1]
    raise ValueError(entry)


COMMON = r'''
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <cstdint>
#include <climits>
static unsigned checks=0,probes=0;static bool parent=true,failPromise=false;
static void check(bool ok,const char* m){checks++;if(!ok){std::fprintf(stderr,"FAIL %s\n",m);std::exit(1);}}
#define MOZ_ASSERT(...) do{}while(0)
#define NS_ASSERTION(...) do{}while(0)
#define NS_WARN_IF(v) (v)
#define MOZ_CRASH(message) do{std::fprintf(stderr,"%s\n",message);std::exit(37);}while(0)
using PRTime=int64_t;constexpr int64_t PR_USEC_PER_MSEC=1000;
using nsresult=int;constexpr int NS_ERROR_FAILURE=1,NS_ERROR_DOM_INVALID_STATE_ERR=2;
struct ErrorResult{int code=0;bool Failed()const{return code!=0;}void Throw(int v){code=v;}ErrorResult& operator=(int v){code=v;return *this;}};
struct nsAutoString:std::string{bool isVoid=false;using std::string::string;nsAutoString(const std::string& s):std::string(s){}bool IsEmpty()const{return empty();}bool IsVoid()const{return isVoid;}void SetIsVoid(bool v){isVoid=v;}};
using nsAString=nsAutoString;
static std::string EmptyString(){return {};}
template<class T>struct Ptr{T* p=nullptr;Ptr(){}Ptr(T* v):p(v){}template<class U>Ptr(const Ptr<U>& v):p(v.p){}T* operator->()const{return p;}operator T*()const{return p;}Ptr forget(){return *this;}};
template<class T>using RefPtr=Ptr<T>;template<class T>using nsCOMPtr=Ptr<T>;template<class T>using already_AddRefed=Ptr<T>;
struct nsIGlobalObject{};using nsPIDOMWindowInner=nsIGlobalObject;
struct GlobalObject{nsIGlobalObject value;nsIGlobalObject* GetAsSupports()const{return const_cast<nsIGlobalObject*>(&value);}};
static nsIGlobalObject* do_QueryInterface(nsIGlobalObject* p){return p;}
static bool NS_IsMainThread(){return true;}static bool XRE_IsParentProcess(){return parent;}
enum class CallerType{System,NonSystem};
struct OptionalTime{bool set=false;long long value=0;bool WasPassed()const{return set;}long long Value()const{return value;}};
struct ChromeFilePropertyBag{bool mExistenceCheck=true,mTemporary=false;nsAutoString mName,mType;OptionalTime mLastModified;};
struct nsIFile{bool exists=true,directory=false,ioError=false;int GetLeafName(nsAutoString& s){s="native-file";return 0;}int GetLastModifiedTime(PRTime* value){probes++;if(!exists||ioError)return NS_ERROR_FAILURE;*value=246;return 0;}};
struct BlobImpl{nsAutoString mName,mContentType;bool mIsFile=true;uint64_t mLength=UINT64_MAX;int64_t mLastModificationDate=INT64_MAX;virtual ~BlobImpl(){}virtual void SetLastModified(int64_t)=0;virtual void SetLazyData(const nsAString&,const nsAString&,uint64_t,int64_t)=0;virtual int64_t GetLastModified(ErrorResult&)=0;};
struct BlobImplBase:BlobImpl{
 BlobImplBase(){}BlobImplBase(const nsAString& n,const nsAString& t,uint64_t l,int64_t d){mName=n;mContentType=t;mLength=l;mLastModificationDate=d;}
 bool IsDateUnknown()const{return mIsFile&&mLastModificationDate==INT64_MAX;}
 void SetLastModified(int64_t aLastModified)override @BASE_SET_TIME@
 void SetLazyData(const nsAString& aName,const nsAString& aContentType,uint64_t aLength,int64_t aLastModifiedDate)override @LAZY_DATA@
 int64_t GetLastModified(ErrorResult&)override{return mLastModificationDate/PR_USEC_PER_MSEC;}
};
struct MultipartBlobImpl:BlobImplBase{bool mIsTemporary=false;explicit MultipartBlobImpl(const std::string&){}void InitializeChromeFile(nsPIDOMWindowInner*,nsIFile* file,const ChromeFilePropertyBag& bag,bool,ErrorResult& error){probes++;if(!file->exists||file->directory||file->ioError){error.Throw(NS_ERROR_FAILURE);return;}mName=bag.mName.empty()?nsAutoString("native-file"):bag.mName;mContentType=bag.mType;mIsTemporary=bag.mTemporary;}};
struct BlobImplFile:BlobImplBase{
 nsIFile* mFile;bool mWholeFile,mIsTemporary;
 @FILE_CONSTRUCTOR@
 void SetLastModified(int64_t aLastModified)override @FILE_SET_TIME@
 int64_t GetLastModified(ErrorResult& aRv)override @FILE_GET_TIME@
};
struct File{BlobImpl* impl;static File* Create(nsIGlobalObject*,BlobImpl* p){return new File{p};}};
struct Promise{bool resolved=false;int rejected=0;File* file=nullptr;static Promise* Create(nsIGlobalObject*,ErrorResult& e){if(failPromise){e.Throw(NS_ERROR_FAILURE);return nullptr;}return new Promise;}void MaybeResolve(File* f){resolved=true;file=f;}void MaybeReject(int e){rejected=e;}};
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--omit-child-guard', action='store_true')
    parser.add_argument('--omit-existence-option', action='store_true')
    parser.add_argument('--omit-temporary', action='store_true')
    parser.add_argument('--source-ref', help='Read the shared helper from a Git revision for a negative control')
    args = parser.parse_args()
    cpp = (ROOT / 'dom/base/File.cpp').read_text()
    header = (ROOT / 'dom/base/File.h').read_text()
    source = helper(subprocess.check_output(['git', 'show', args.source_ref + ':dom/base/File.cpp'], cwd=ROOT, text=True) if args.source_ref else cpp)
    if args.omit_child_guard:
        source = source.replace('if (!XRE_IsParentProcess())', 'if (false)')
    if args.omit_existence_option:
        source = source.replace('if (aBag.mExistenceCheck)', 'if (true)')
    if args.omit_temporary:
        source = source.replace('aBag.mType, aBag.mTemporary)', 'aBag.mType, false)')
    constructor_start = header.index('  BlobImplFile(nsIFile* aFile, const nsAString& aName,')
    constructor_end = header.index('\n\n  // Overrides', constructor_start)
    common = COMMON.replace('@FILE_CONSTRUCTOR@', header[constructor_start:constructor_end])
    for key, text, entry in [
        ('BASE_SET_TIME', cpp, 'BlobImplBase::SetLastModified('),
        ('LAZY_DATA', header, 'SetLazyData(const nsAString& aName, const nsAString& aContentType,'),
        ('FILE_SET_TIME', cpp, 'BlobImplFile::SetLastModified('),
        ('FILE_GET_TIME', cpp, 'BlobImplFile::GetLastModified('),
    ]:
        common = common.replace('@' + key + '@', body(text, entry))
    program = common + source + r'''
int main(){
 GlobalObject global;
 for(bool exists:{false,true})for(bool directory:{false,true})for(bool existence:{false,true})for(bool temporary:{false,true})for(bool system:{false,true})for(bool isParent:{false,true})for(bool timestamp:{false,true})for(bool mime:{false,true})for(bool name:{false,true})for(long long modified:{-2,0,790}){
  nsIFile input;input.exists=exists;input.directory=directory;ChromeFilePropertyBag bag;bag.mExistenceCheck=existence;bag.mTemporary=temporary;bag.mName=name?"override":"";bag.mType=mime?"custom/type":"";bag.mLastModified={timestamp,modified};parent=isParent;ErrorResult error;probes=0;
  auto promise=CreateChromeFile(global,&input,bag,true,system?CallerType::System:CallerType::NonSystem,error);
  if(!system){check(error.Failed()&&!promise.p&&probes==0,"non-system callers cannot probe files");continue;}
  if(!isParent){check(!error.Failed()&&promise->rejected==NS_ERROR_DOM_INVALID_STATE_ERR&&probes==0,"unsupported children reject without file probes");continue;}
  if(existence&&(!exists||directory)){check(error.Failed()&&!promise.p,"default existence/directory errors propagate");continue;}
  check(!error.Failed()&&promise->resolved,"successful creation resolves Promise");auto blob=promise->file->impl;
  check(blob->mName==(name?"override":"native-file")&&blob->mContentType==(mime?"custom/type":""),"metadata preserved");
  check((existence?dynamic_cast<MultipartBlobImpl*>(blob)->mIsTemporary:dynamic_cast<BlobImplFile*>(blob)->mIsTemporary)==temporary,"temporary flag preserved on checked and lazy paths");
  check(probes==(existence?1u:0u),"disabled existence check does not probe file");
  if(timestamp)check(blob->GetLastModified(error)==modified&&!error.Failed(),"custom timestamps retain millisecond units including zero/negative");
  if(!existence){
   check(blob->mLength==UINT64_MAX,"lazy length sentinel preserved");
   check(blob->mContentType.IsVoid()==!mime,"empty MIME type remains lazy");
   check(probes==0,"custom/default lazy metadata construction avoids filesystem probe");
   if(!timestamp){
    check(blob->mLastModificationDate==INT64_MAX,"default timestamp sentinel remains lazy");
    auto time=blob->GetLastModified(error);
    check(exists?(time==246&&!error.Failed()):error.Failed(),"default timestamp queries real-file adapter and propagates missing error");
   }
  }
 }
 failPromise=true;parent=true;ErrorResult error;nsIFile file;ChromeFilePropertyBag bag;probes=0;auto result=CreateChromeFile(global,&file,bag,true,CallerType::System,error);check(error.Failed()&&!result.p&&probes==0,"Promise allocation failure propagates without probe");
 std::printf("PASS %u actual helper policy checks; bounded adapters, no native filesystem/lifetime claim\n",checks);
}
'''
    with tempfile.TemporaryDirectory(prefix='bluefox54-file-policy-') as directory:
        source_path = Path(directory) / 'probe.cpp'
        binary = Path(directory) / 'probe'
        source_path.write_text(program)
        subprocess.run(['c++', '-std=c++17', str(source_path), '-o', str(binary)], check=True)
        return subprocess.run([str(binary)]).returncode


if __name__ == '__main__':
    raise SystemExit(main())
