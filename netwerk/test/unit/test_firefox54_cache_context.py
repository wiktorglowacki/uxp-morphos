#!/usr/bin/env python3
"""Check actual cache context selection, getters and queued callback bodies.

Index records, key parsing, thread dispatch and callback services are bounded
adapters. The registered cache test separately uses actual native services.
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
    parser.add_argument('--stats-source', type=Path)
    parser.add_argument('--lose-callback-context', action='store_true')
    parser.add_argument('--omit-visitor-guards', action='store_true')
    args = parser.parse_args()
    index = (args.stats_source or ROOT / 'netwerk/cache2/CacheIndex.cpp').read_text()
    storage = (ROOT / 'netwerk/cache2/CacheStorageService.cpp').read_text()
    header = (ROOT / 'netwerk/cache2/CacheIndex.h').read_text()
    entry = (ROOT / 'netwerk/cache2/CacheEntry.cpp').read_text()
    stats = extract(index, 'CacheIndex::GetCacheStats(')
    matcher = extract(header, '  static bool RecordMatchesLoadContextInfo(')
    getter = extract(entry, 'CacheEntry::GetLoadContextInfo(')
    visit = extract(storage, 'CacheStorageService::AsyncVisitAllStorages(')
    walk = extract(storage, 'CacheStorageService::WalkStorageEntries(')
    callback = extract(storage[storage.index('class WalkDiskCacheRunnable'):], '  virtual void OnEntryInfo(')
    if args.lose_callback_context:
        callback = callback.replace('    info->mInfo = aInfo;\n', '')
    if args.omit_visitor_guards:
        visit = visit.replace('  NS_ENSURE_ARG(aVisitor);\n', '')
        walk = walk.replace('  NS_ENSURE_ARG(aVisitor);\n', '')
    code = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
static void check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}}
using nsresult=int;constexpr int NS_OK=0,NS_ERROR_FAILURE=1,NS_ERROR_NOT_INITIALIZED=2,
 NS_ERROR_NOT_AVAILABLE=3,NS_ERROR_INVALID_ARG=4;
#define MOZ_ASSERT(v) check(v,"nonnull context required for filtered matching")
#define NS_IMETHODIMP nsresult
#define LOG(v) do{}while(0)
#define NS_ENSURE_FALSE(v,e) do{if(v)return e;}while(0)
#define NS_ENSURE_ARG(v) do{if(!(v))return NS_ERROR_INVALID_ARG;}while(0)
static bool NS_FAILED(nsresult v){return v!=NS_OK;}
struct Rc {unsigned refs=0;void AddRef(){refs++;}void Release(){check(refs>0,"balanced reference release");if(!--refs)delete this;}virtual ~Rc(){}};
template<class T>struct Handle {
 T* p=nullptr;Handle(){}Handle(T* v):p(v){if(p)p->AddRef();}
 Handle(const Handle& v):Handle(v.p){}~Handle(){if(p)p->Release();}
 Handle& operator=(T* v){if(v)v->AddRef();if(p)p->Release();p=v;return *this;}
 Handle& operator=(const Handle& v){return *this=v.p;}
 T* operator->()const{return p;}operator T*()const{return p;}
 void forget(T** out){*out=p;p=nullptr;}
};
template<class T>using RefPtr=Handle<T>;
template<class T>using nsCOMPtr=Handle<T>;
using nsACString=std::string;using nsCString=std::string;
static unsigned liveContexts=0;
struct Attributes {unsigned userContextId=0;};
struct nsILoadContextInfo:Rc {
 bool privateContext=false,anonymous=false;Attributes attributes;
 nsILoadContextInfo(){liveContexts++;}~nsILoadContextInfo(){liveContexts--;}
 bool IsPrivate(){return privateContext;}bool IsAnonymous(){return anonymous;}
 const Attributes* OriginAttributesPtr(){return &attributes;}
};
static unsigned GetOriginAttrsHash(const Attributes& attrs){return attrs.userContextId;}
struct Record {unsigned mOriginAttrsHash,mFlags,size;};
struct CacheIndexRecordWrapper {Record value;Record* Get(){return &value;}};
struct CacheIndexEntry {
 static constexpr unsigned kAnonymousMask=1;
 static unsigned GetFileSize(Record* record){return record->size;}
 MATCHER
};
struct FrecencyArray {
 std::vector<CacheIndexRecordWrapper*> entries;
 struct Iterator {FrecencyArray& array;size_t offset=0;bool Done(){return offset==array.entries.size();}void Next(){offset++;}CacheIndexRecordWrapper* Get(){return array.entries[offset];}};
 Iterator Iter(){return Iterator{*this};}
};
struct StaticMutexAutoLock {explicit StaticMutexAutoLock(int){}};
struct CacheIndex:Rc {
 static int sLock;bool usable=true;FrecencyArray mFrecencyArray;
 bool IsIndexUsable(){return usable;}
 static nsresult GetCacheStats(nsILoadContextInfo*,uint32_t*,uint32_t*);
};
int CacheIndex::sLock=0;static RefPtr<CacheIndex> gInstance;
nsresult STATS
namespace CacheFileUtils {
 static RefPtr<nsILoadContextInfo> parsed;
 static std::string requested;
 static nsCOMPtr<nsILoadContextInfo> ParseKey(const std::string& key){requested=key;return key=="valid-storage-key"?parsed:RefPtr<nsILoadContextInfo>();}
}
struct CacheEntry {std::string mStorageID="valid-storage-key";nsresult GetLoadContextInfo(nsILoadContextInfo**);};
nsresult GETTER
struct Callback:Rc {};
using nsICacheStorageVisitor=Callback;
struct CacheStorage {bool disk=true;RefPtr<nsILoadContextInfo> info;bool WriteToDisk()const{return disk;}nsILoadContextInfo* LoadInfo()const{return info;}};
static unsigned diskDispatches=0,memoryDispatches=0;
static nsresult dispatchStatus=NS_OK;
struct WalkDiskCacheRunnable:Rc {
 struct OnCacheEntryInfoRunnable:Rc {
  RefPtr<WalkDiskCacheRunnable> mWalker;std::string mURISpec,mIdEnhance;
  int64_t mDataSize=0;int32_t mFetchCount=0;uint32_t mLastModifiedTime=0,mExpirationTime=0;
  bool mPinned=false;nsCOMPtr<nsILoadContextInfo> mInfo;
  explicit OnCacheEntryInfoRunnable(WalkDiskCacheRunnable* walker):mWalker(walker){}
 };
 RefPtr<nsILoadContextInfo> context;bool entries;RefPtr<Callback> callback;
 WalkDiskCacheRunnable(nsILoadContextInfo* c,bool e,Callback* cb):context(c),entries(e),callback(cb){}
 nsresult Walk(){diskDispatches++;return dispatchStatus;}
 void OnEntryInfo(const nsACString&,const nsACString&,int64_t,int32_t,uint32_t,uint32_t,bool,nsILoadContextInfo*);
};
struct WalkMemoryCacheRunnable:Rc {
 WalkMemoryCacheRunnable(nsILoadContextInfo*,bool,Callback*){}
 nsresult Walk(){memoryDispatches++;return dispatchStatus;}
};
static std::vector<RefPtr<WalkDiskCacheRunnable::OnCacheEntryInfoRunnable>> queued;
static void NS_DispatchToMainThread(WalkDiskCacheRunnable::OnCacheEntryInfoRunnable* callback){queued.emplace_back(callback);}
CALLBACK
struct CacheStorageService {
 bool mShutdown=false;
 nsresult AsyncVisitAllStorages(Callback*,bool);
 nsresult WalkStorageEntries(CacheStorage const*,bool,Callback*);
};
nsresult VISIT
nsresult WALK
int main(){
 gInstance=new CacheIndex;CacheIndexRecordWrapper records[8];
 for(unsigned i=0;i<8;i++){records[i].value={i/2,i%2,i+1};gInstance->mFrecencyArray.entries.push_back(&records[i]);}
 uint32_t size=999,count=999;
 check(CacheIndex::GetCacheStats(nullptr,&size,&count)==NS_OK&&size==36&&count==8,"null context selects every current index record");
 for(unsigned user=0;user<5;user++)for(bool anonymous:{false,true})for(bool privateContext:{false,true}){
  RefPtr<nsILoadContextInfo> info=new nsILoadContextInfo;info->attributes.userContextId=user;info->anonymous=anonymous;info->privateContext=privateContext;
  unsigned expectedCount=!privateContext&&user<4;unsigned expectedSize=expectedCount?(user*2+unsigned(anonymous)+1):0;
  check(CacheIndex::GetCacheStats(info,&size,&count)==NS_OK&&count==expectedCount&&size==expectedSize,"filtered context stats preserve anonymous/container/private separation");
 }
 gInstance->usable=false;check(CacheIndex::GetCacheStats(nullptr,&size,&count)==NS_ERROR_NOT_AVAILABLE,"unusable index rejected");gInstance=nullptr;
 check(CacheIndex::GetCacheStats(nullptr,&size,&count)==NS_ERROR_NOT_INITIALIZED,"missing index rejected");
 CacheEntry entry;CacheFileUtils::parsed=new nsILoadContextInfo;CacheFileUtils::parsed->attributes.userContextId=7;
 nsILoadContextInfo* result=nullptr;check(entry.GetLoadContextInfo(&result)==NS_OK&&result==CacheFileUtils::parsed,"entry getter transfers strong context from storage key");
 check(CacheFileUtils::requested==entry.mStorageID,"entry getter parses actual storage ID");result->Release();
 entry.mStorageID="invalid";result=nullptr;check(entry.GetLoadContextInfo(&result)==NS_ERROR_FAILURE&&result==nullptr,"malformed context rejected");CacheFileUtils::parsed=nullptr;
 RefPtr<Callback> sink=new Callback;CacheStorageService service;CacheStorage storage;
 for(bool entries:{false,true}){
  check(service.AsyncVisitAllStorages(sink,entries)==NS_OK,"all-storage walk dispatched");
  unsigned before=diskDispatches;check(service.AsyncVisitAllStorages(nullptr,entries)==NS_ERROR_INVALID_ARG&&diskDispatches==before,"null visitor rejected before all-storage dispatch");
  check(service.WalkStorageEntries(&storage,entries,nullptr)==NS_ERROR_INVALID_ARG&&diskDispatches==before,"null visitor rejected before existing storage dispatch");
 }
 dispatchStatus=NS_ERROR_FAILURE;check(service.AsyncVisitAllStorages(sink,true)==dispatchStatus,"all-storage dispatch failure propagated");
 service.mShutdown=true;unsigned before=diskDispatches;check(service.AsyncVisitAllStorages(sink,true)==NS_ERROR_NOT_INITIALIZED&&diskDispatches==before,"shutdown prevents queued work");service.mShutdown=false;
 dispatchStatus=NS_OK;storage.disk=false;check(service.WalkStorageEntries(&storage,true,sink)==NS_OK&&memoryDispatches==1,"existing memory walker preserved");
 RefPtr<WalkDiskCacheRunnable> walker=new WalkDiskCacheRunnable(nullptr,true,sink);
 {RefPtr<nsILoadContextInfo> info=new nsILoadContextInfo;info->attributes.userContextId=3;walker->OnEntryInfo("http://cache/","id",42,2,10,20,true,info);}
 check(liveContexts==1&&queued.size()==1,"context retained after producer returns and before main-thread delivery");
 walker=nullptr;check(queued[0]->mWalker&&queued[0]->mInfo&&queued[0]->mInfo->attributes.userContextId==3,"queued callback owns walker and original context");
 check(queued[0]->mURISpec=="http://cache/"&&queued[0]->mDataSize==42&&queued[0]->mPinned,"queued callback retains metadata");queued.clear();check(liveContexts==0,"queued context released exactly when callback is discarded");
 std::puts("PASS: actual cache stats20 context states, getter errors, queued lifetime, null visitors, dispatch/shutdown and existing memory routing");
}
'''
    replacements = {
        'MATCHER': matcher, 'STATS': stats, 'GETTER': getter,
        'CALLBACK': callback.replace('  virtual void OnEntryInfo(', 'void WalkDiskCacheRunnable::OnEntryInfo(').replace(' override\n', '\n'),
        'VISIT': visit, 'WALK': walk,
    }
    for key, value in replacements.items():
        code = code.replace(key, value)
    with tempfile.TemporaryDirectory(prefix='bluefox-cache-context-') as directory:
        source = Path(directory) / 'probe.cpp'
        source.write_text(code)
        binary = Path(directory) / 'probe'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(source), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
