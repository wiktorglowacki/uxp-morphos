#!/usr/bin/env python3
"""Check actual predictor reset bookkeeping with bounded cache services.

The adapter invokes real resetter bodies with synchronous and queued success,
storage errors and open errors. Native cache/observer execution is separate.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def extract(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    cursor, depth = opening + 1, 1
    while depth:
        depth += (source[cursor] == '{') - (source[cursor] == '}')
        cursor += 1
    return source[start:cursor]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--omit-entry-errors', action='store_true')
    parser.add_argument('--omit-dispatch-error', action='store_true')
    args = parser.parse_args()
    source = (ROOT / 'netwerk/base/Predictor.cpp').read_text()
    reset = extract(source, 'Predictor::Reset()')
    complete = extract(source, 'Predictor::Resetter::OnCacheEntryVisitCompleted()')
    available = extract(source, 'Predictor::Resetter::OnCacheEntryAvailable(')
    if args.omit_entry_errors:
        complete = complete.replace('    if (NS_FAILED(rv)) {\n      OnCacheEntryAvailable(nullptr, false, nullptr, rv);\n      continue;\n    }', '    NS_ENSURE_SUCCESS(rv, rv);')
        complete = complete.replace('    if (NS_FAILED(rv)) {\n      OnCacheEntryAvailable(nullptr, false, nullptr, rv);\n    }', '')
    if args.omit_dispatch_error:
        reset = reset.replace('  NS_ENSURE_SUCCESS(rv, rv);\n', '')
    code = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
static void check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}}
using nsresult=int;constexpr int NS_OK=0,NS_ERROR_FAILURE=1;
static bool NS_FAILED(nsresult result){return result!=NS_OK;}static bool NS_IsMainThread(){return true;}
#define MOZ_ASSERT(...) do{}while(0)
#define MOZ_DIAGNOSTIC_ASSERT(...) do{}while(0)
#define PREDICTOR_LOG(...) do{}while(0)
#define NS_ENSURE_SUCCESS(r,e) do{if(NS_FAILED(r))return e;}while(0)
struct Rc {unsigned refs=0;void AddRef(){refs++;}void Release(){check(refs>0,"balanced references");if(!--refs)delete this;}virtual ~Rc(){}};
template<class T>struct Handle {
 T* p=nullptr;Handle(){}Handle(T* v):p(v){if(p)p->AddRef();}Handle(const Handle& v):Handle(v.p){}~Handle(){if(p)p->Release();}
 Handle& operator=(T* v){if(v)v->AddRef();if(p)p->Release();p=v;return *this;}operator T*()const{return p;}T* operator->()const{return p;}
};
template<class T>using RefPtr=Handle<T>;template<class T>using nsCOMPtr=Handle<T>;
template<class T>T** getter_AddRefs(Handle<T>& value){value=nullptr;return &value.p;}
template<class T>struct nsTArray:std::vector<T>{unsigned Length()const{return this->size();}void SwapElements(nsTArray& other){this->swap(other);}void AppendElement(const T& value){this->push_back(value);}};
struct nsCString:std::string {using std::string::string;const char* BeginReading()const{return c_str();}};
static nsCString EmptyCString(){return {};}
struct nsIURI:Rc {void GetAsciiSpec(nsCString& value){value="http://reset/";}};
struct nsILoadContextInfo:Rc {unsigned id;explicit nsILoadContextInfo(unsigned value):id(value){}};
struct nsIApplicationCache {};
struct Config {unsigned storageFailures=0,openFailures=0;bool synchronous=false;};
static unsigned deletedKeys=0;
struct nsICacheEntry {void VisitMetaData(void*);void SetMetaDataElement(const char*,const char* value){check(value==nullptr,"reset removes metadata");deletedKeys++;}};
struct nsICacheStorage:Rc {
 static constexpr unsigned OPEN_READONLY=1,OPEN_SECRETLY=2,CHECK_MULTITHREADED=4;
 unsigned context;Config config;nsICacheStorage(unsigned id,Config cfg):context(id),config(cfg){}
 nsresult AsyncOpenURI(nsIURI*,const nsCString&,unsigned,Rc*);
};
struct StorageService:Rc {
 Config config;nsresult visitResult=NS_OK;unsigned visits=0;std::vector<unsigned> contexts;
 nsresult AsyncVisitAllStorages(Rc*,bool){visits++;return visitResult;}
 nsresult DiskCacheStorage(nsILoadContextInfo* info,bool,nsICacheStorage** storage){contexts.push_back(info->id);if(config.storageFailures&(1u<<info->id))return NS_ERROR_FAILURE;*storage=new nsICacheStorage(info->id,config);(*storage)->AddRef();return NS_OK;}
};
static bool child=false;static bool IsNeckoChild(){return child;}
struct Child {unsigned resets=0;void SendPredReset(){resets++;}};static Child childStorage;static Child* gNeckoChild=&childStorage;
struct Predictor:Rc {
 bool mInitialized=true,mEnabled=true;RefPtr<StorageService> mCacheStorageService=new StorageService;
 class Resetter:public Rc {
 public:
  uint32_t mEntriesToVisit=0;unsigned completions=0;RefPtr<Predictor> mPredictor;
  nsTArray<nsCString> mKeysToDelete;nsTArray<nsCOMPtr<nsIURI>> mURIsToVisit;nsTArray<nsCOMPtr<nsILoadContextInfo>> mInfosToVisit;
  explicit Resetter(Predictor* predictor):mPredictor(predictor){}
  void Complete(){completions++;}
  nsresult OnCacheEntryAvailable(nsICacheEntry*,bool,nsIApplicationCache*,nsresult);
  nsresult OnCacheEntryVisitCompleted();
 };
 nsresult Reset();
};
void nsICacheEntry::VisitMetaData(void* callback){static_cast<Predictor::Resetter*>(callback)->mKeysToDelete.AppendElement("predictor-owned-key");}
static std::vector<RefPtr<Rc>> pending;
static void deliver(Rc* callback){nsICacheEntry entry;static_cast<Predictor::Resetter*>(callback)->OnCacheEntryAvailable(&entry,false,nullptr,NS_OK);}
nsresult nsICacheStorage::AsyncOpenURI(nsIURI*,const nsCString&,unsigned,Rc* callback){if(config.openFailures&(1u<<context))return NS_ERROR_FAILURE;if(config.synchronous)deliver(callback);else pending.emplace_back(callback);return NS_OK;}
nsresult RESET
nsresult AVAILABLE
nsresult COMPLETE
int main(){
 unsigned cases=0;
 for(unsigned storageErrors=0;storageErrors<16;storageErrors++)for(unsigned openErrors=0;openErrors<16;openErrors++)for(bool synchronous:{false,true}){
  RefPtr<Predictor> predictor=new Predictor;predictor->mCacheStorageService->config={storageErrors,openErrors,synchronous};
  RefPtr<Predictor::Resetter> resetter=new Predictor::Resetter(predictor);
  for(unsigned i=0;i<4;i++){resetter->mEntriesToVisit++;resetter->mURIsToVisit.AppendElement(new nsIURI);resetter->mInfosToVisit.AppendElement(new nsILoadContextInfo(i));}
  deletedKeys=0;check(resetter->OnCacheEntryVisitCompleted()==NS_OK,"reset continues after per-context cache errors");
  unsigned expectedSuccesses=0;for(unsigned i=0;i<4;i++)if(!((storageErrors|openErrors)&(1u<<i)))expectedSuccesses++;
  check(resetter->completions==(synchronous||!expectedSuccesses?1u:0u),"completion waits for all actual pending callbacks");
  for(auto& callback:pending)deliver(callback);pending.clear();
  check(resetter->completions==1&&resetter->mEntriesToVisit==0,"mixed success/error reset completes exactly once");
  check(deletedKeys==expectedSuccesses,"successful contexts remove metadata once");
  check(predictor->mCacheStorageService->contexts==std::vector<unsigned>({0,1,2,3}),"each entry opens its original context without early abort");cases++;
 }
 RefPtr<Predictor> predictor=new Predictor;RefPtr<Predictor::Resetter> empty=new Predictor::Resetter(predictor);
 check(empty->OnCacheEntryVisitCompleted()==NS_OK&&empty->completions==1,"empty reset completes once");
 predictor->mCacheStorageService->visitResult=NS_ERROR_FAILURE;
 check(predictor->Reset()==NS_ERROR_FAILURE,"initial visit dispatch failure propagates");
 unsigned before=predictor->mCacheStorageService->visits;predictor->mEnabled=false;check(predictor->Reset()==NS_OK&&predictor->mCacheStorageService->visits==before,"disabled reset remains inert");
 predictor->mEnabled=true;predictor->mInitialized=false;check(predictor->Reset()==NS_OK&&predictor->mCacheStorageService->visits==before,"uninitialized reset remains inert");
 predictor->mInitialized=true;child=true;check(predictor->Reset()==NS_OK&&childStorage.resets==1&&predictor->mCacheStorageService->visits==before,"child reset forwarding preserved");
 std::printf("PASS: actual reset bodies %u context/error/dispatch-order combinations; exactly-once completion and error propagation\n",cases);
}
'''.replace('RESET', reset).replace('AVAILABLE', available).replace('COMPLETE', complete)
    with tempfile.TemporaryDirectory(prefix='bluefox-predictor-reset-') as directory:
        cpp = Path(directory) / 'probe.cpp'
        cpp.write_text(code)
        binary = Path(directory) / 'probe'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(cpp), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
