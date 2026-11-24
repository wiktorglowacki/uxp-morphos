#!/usr/bin/env python3
"""Run actual predictor principal, storage, prefetch and queue bodies.

Principal creation, channels, cache I/O and reference services are bounded
adapters; this does not certify native sockets, DNS or asynchronous cache I/O.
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


COMMON = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
static void check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}}
using nsresult=int;constexpr int NS_OK=0,NS_ERROR_FAILURE=1,NS_ERROR_UNEXPECTED=2;
static bool NS_FAILED(nsresult r){return r!=NS_OK;}static bool NS_SUCCEEDED(nsresult r){return r==NS_OK;}
static bool NS_IsMainThread(){return true;}
#define MOZ_ASSERT(...) do{}while(0)
#define PREDICTOR_LOG(...) do{}while(0)
#define NS_ENSURE_TRUE(v,e) do{if(!(v))return e;}while(0)
#define NS_ENSURE_SUCCESS(v,e) do{if(NS_FAILED(v))return e;}while(0)
struct Rc {unsigned refs=0;void AddRef(){refs++;}void Release(){check(refs>0,"balanced adapter references");if(!--refs)delete this;}virtual ~Rc(){}};
template<class T>struct Handle {
 T* p=nullptr;Handle(){}Handle(T* v):p(v){if(p)p->AddRef();}Handle(const Handle& v):Handle(v.p){}~Handle(){if(p)p->Release();}
 Handle& operator=(T* v){if(v)v->AddRef();if(p)p->Release();p=v;return *this;}Handle& operator=(const Handle& v){return *this=v.p;}
 operator T*()const{return p;}T* operator->()const{check(p!=nullptr,"missing context must be handled before dereference");return p;}T* get()const{return p;}
};
template<class T>using nsCOMPtr=Handle<T>;template<class T>using RefPtr=Handle<T>;
template<class T>T** getter_AddRefs(Handle<T>& p){p=nullptr;return &p.p;}
template<class T>struct nsTArray:std::vector<T>{unsigned Length()const{return this->size();}void AppendElement(const T& v){this->push_back(v);}void SwapElements(nsTArray& v){this->swap(v);}};
struct nsCString:std::string {using std::string::string;const char* BeginReading()const{return c_str();}};
using nsAutoCString=nsCString;
static nsCString EmptyCString(){return {};}
struct Attributes {
 unsigned mAppId=0,mUserContextId=0,mPrivateBrowsingId=0;bool mInIsolatedMozBrowser=false;std::string mFirstPartyDomain,mAddonId;
 bool operator==(const Attributes& a)const{return mAppId==a.mAppId&&mUserContextId==a.mUserContextId&&mPrivateBrowsingId==a.mPrivateBrowsingId&&mInIsolatedMozBrowser==a.mInIsolatedMozBrowser&&mFirstPartyDomain==a.mFirstPartyDomain&&mAddonId==a.mAddonId;}
};
struct NeckoOriginAttributes:Attributes {};
struct PrincipalOriginAttributes:Attributes {void InheritFromNecko(const NeckoOriginAttributes&);};
void INHERIT
struct nsIURI:Rc {
 std::string scheme="http";void SchemeIs(const char* s,bool* result){*result=scheme==s;}
 void GetAsciiSpec(nsCString& s){s="http://127.0.0.1/predictor";}void GetAsciiHost(nsCString& s){s="127.0.0.1";}
};
'''


def identity_program(source, principal, old_link, omit_guards, omit_stamp, omit_storage):
    link = extract(old_link or source, 'Predictor::PredictForLink(')
    if old_link:
        link = link.replace('nsINetworkPredictorVerifier *verifier)',
                            'const NeckoOriginAttributes& originAttributes, nsINetworkPredictorVerifier *verifier)')
    prefetch = extract(source, 'Predictor::Prefetch(')
    run = extract(source, 'Predictor::RunPredictions(')
    selectors = []
    gates = []
    for name in ['PredictNative', 'LearnNative']:
        function = extract(source, 'Predictor::' + name + '(')
        start = function.index('  nsCOMPtr<nsICacheStorage> cacheDiskStorage;')
        end = function.index('  NS_ENSURE_SUCCESS(rv, rv);', start) + len('  NS_ENSURE_SUCCESS(rv, rv);')
        selection = function[start:end]
        if omit_storage:
            selection = selection.replace('new LoadContextInfo(false, originAttributes)',
                                          'new LoadContextInfo(false, NeckoOriginAttributes())')
        declaration = '' if 'nsresult rv =' in selection else 'nsresult rv=NS_OK;'
        selectors.append('static nsresult select' + name + '(const NeckoOriginAttributes& originAttributes, StorageService* mCacheStorageService){' + declaration + selection + '\nreturn NS_OK;\n}')
        start = function.index('  if (!mInitialized) {')
        end = function.index('  if (!IsNullOrHttp', start)
        gates.append('static int gate' + name + '(const NeckoOriginAttributes& originAttributes,bool mInitialized,bool mEnabled){' + function[start:end] + '\nreturn 1;\n}')
    if omit_guards:
        link = link.replace('  if (!principal) {\n    return;\n  }\n', '')
        run = run.replace('    if (!principal) {\n      continue;\n    }\n', '')
    if omit_stamp:
        prefetch = prefetch.replace('rv = loadInfo->SetOriginAttributes(originAttributes);', 'rv = NS_OK;')
    program = COMMON + r'''
struct nsIPrincipal:Rc {PrincipalOriginAttributes attrs;};
static bool failPrincipal=false;
struct BasePrincipal {
 static nsIPrincipal* CreateCodebasePrincipal(nsIURI*,const PrincipalOriginAttributes& attrs){if(failPrincipal)return nullptr;auto p=new nsIPrincipal;p->attrs=attrs;return p;}
};
struct nsContentUtils {static nsIPrincipal* GetSystemPrincipal(){return nullptr;}};
struct nsILoadInfo:Rc {
 static constexpr unsigned SEC_ALLOW_CROSS_ORIGIN_DATA_IS_NULL=1;NeckoOriginAttributes attrs;nsresult setterResult=NS_OK;
 nsresult SetOriginAttributes(const NeckoOriginAttributes& a){if(setterResult==NS_OK)attrs=a;return setterResult;}
};
struct nsIStreamListener:Rc {};
struct nsIChannel:Rc {
 RefPtr<nsILoadInfo> info=new nsILoadInfo;bool http=true,opened=false;nsresult openResult=NS_OK;
 nsILoadInfo* GetLoadInfo(){return info;}void SetReferrer(nsIURI*){}nsresult AsyncOpen2(nsIStreamListener*){opened=true;return openResult;}
};
using nsIHttpChannel=nsIChannel;
static nsIChannel* do_QueryInterface(const RefPtr<nsIChannel>& channel){return channel->http?channel.p:nullptr;}
struct nsIContentPolicy {static constexpr unsigned TYPE_OTHER=1;};struct nsIRequest {static constexpr unsigned LOAD_BACKGROUND=1;};
static RefPtr<nsIChannel> lastChannel;static bool missingLoadInfo=false,wrongChannel=false;
static nsresult createResult=NS_OK,setterResult=NS_OK,openResult=NS_OK;
static nsresult NS_NewChannel(nsIChannel** result,nsIURI*,nsIPrincipal*,unsigned,unsigned,void*,void*,unsigned){
 if(NS_FAILED(createResult))return createResult;lastChannel=new nsIChannel;lastChannel->info->setterResult=setterResult;lastChannel->openResult=openResult;
 if(missingLoadInfo)lastChannel->info=nullptr;lastChannel->http=!wrongChannel;*result=lastChannel;(*result)->AddRef();return NS_OK;
}
struct nsINetworkPredictorVerifier:Rc {unsigned connects=0,dns=0;void OnPredictPreconnect(nsIURI*){connects++;}void OnPredictDNS(nsIURI*){dns++;}};
struct Speculative:Rc {
 struct Call {bool hasPrincipal;PrincipalOriginAttributes attrs;};std::vector<Call> calls;
 void SpeculativeConnect2(nsIURI*,nsIPrincipal* principal,void*){Call c{};c.hasPrincipal=principal;if(principal)c.attrs=principal->attrs;calls.push_back(c);}
};
struct nsICancelable:Rc {};struct nsIThread:Rc {};
static nsIThread* do_GetMainThread(){static RefPtr<nsIThread> thread=new nsIThread;return thread;}
struct nsIDNSService:Rc {
 static constexpr unsigned RESOLVE_PRIORITY_MEDIUM=1,RESOLVE_SPECULATE=2;
 unsigned calls=0;void AsyncResolve(const nsCString&,unsigned,void*,void*,nsICancelable** out){calls++;*out=new nsICancelable;(*out)->AddRef();}
};
struct Predictor;
struct PrefetchListener:nsIStreamListener {PrefetchListener(nsINetworkPredictorVerifier*,nsIURI*,Predictor*){}};
struct nsILoadContextInfo:Rc {NeckoOriginAttributes attrs;bool IsPrivate(){return attrs.mPrivateBrowsingId>0;}const NeckoOriginAttributes* OriginAttributesPtr(){return &attrs;}};
struct nsHttpRequestHead {void Method(nsCString& value){value="GET";}};struct nsHttpResponseHead {};
struct Predictor:Rc {
 static RefPtr<Predictor> sSelf;std::vector<NeckoOriginAttributes> cacheabilityContexts;
 static void UpdateCacheability(nsIURI*,nsIURI*,uint32_t,nsHttpRequestHead&,nsHttpResponseHead*,nsILoadContextInfo*);
 void UpdateCacheabilityInternal(nsIURI*,nsIURI*,uint32_t,const nsCString&,const NeckoOriginAttributes& attrs){cacheabilityContexts.push_back(attrs);}
 bool mEnableHoverOnSSL=true;RefPtr<Speculative> mSpeculativeService=new Speculative;RefPtr<nsIDNSService> mDnsService=new nsIDNSService;void* mDNSListener=nullptr;
 nsTArray<nsCOMPtr<nsIURI>> mPrefetches,mPreconnects,mPreresolves;
 void PredictForLink(nsIURI*,nsIURI*,const NeckoOriginAttributes&,nsINetworkPredictorVerifier*);
 nsresult Prefetch(nsIURI*,nsIURI*,const NeckoOriginAttributes&,nsINetworkPredictorVerifier*);
 bool RunPredictions(nsIURI*,const NeckoOriginAttributes&,nsINetworkPredictorVerifier*);
};
void LINK
nsresult PREFETCH
bool RUN
RefPtr<Predictor> Predictor::sSelf;
static bool URI_GATE
void CACHEABILITY
struct LoadContextInfo:Rc {NeckoOriginAttributes attrs;LoadContextInfo(bool,const NeckoOriginAttributes& a):attrs(a){}};
struct nsICacheStorage:Rc {};
struct StorageService {
 std::vector<NeckoOriginAttributes> selected;nsresult result=NS_OK;
 nsresult DiskCacheStorage(LoadContextInfo* info,bool,nsICacheStorage** storage){selected.push_back(info->attrs);if(NS_FAILED(result))return result;*storage=new nsICacheStorage;(*storage)->AddRef();return NS_OK;}
};
SELECTORS
GATES
int main(){
 RefPtr<nsIURI> target=new nsIURI,source=new nsIURI;RefPtr<nsINetworkPredictorVerifier> verifier=new nsINetworkPredictorVerifier;
 unsigned states=0;
 for(unsigned user:{0,1,7})for(bool browser:{false,true})for(unsigned privacy:{0,1})for(const char* domain:{"","first.example"}){
  NeckoOriginAttributes attrs;attrs.mAppId=17;attrs.mUserContextId=user;attrs.mInIsolatedMozBrowser=browser;attrs.mPrivateBrowsingId=privacy;attrs.mFirstPartyDomain=domain;attrs.mAddonId="source-addon";
  PrincipalOriginAttributes expected;expected.InheritFromNecko(attrs);
  Predictor predictor;predictor.PredictForLink(target,source,attrs,verifier);
  check(predictor.mSpeculativeService->calls.size()==1&&predictor.mSpeculativeService->calls[0].hasPrincipal,"link preconnect must supply a principal, never system fallback");
  check(predictor.mSpeculativeService->calls[0].attrs==expected&&expected.mAddonId.empty(),"link principal inherits network fields and excludes source addon identity");
  check(predictor.Prefetch(target,source,attrs,verifier)==NS_OK&&lastChannel->opened&&lastChannel->info->attrs==attrs,"prefetch stamps full network context before open");
  predictor.mPrefetches.AppendElement(target);predictor.mPreconnects.AppendElement(target);predictor.mPreresolves.AppendElement(target);
  check(predictor.RunPredictions(source,attrs,verifier),"queued predictions execute");
  check(predictor.mSpeculativeService->calls.size()==2&&predictor.mSpeculativeService->calls[1].attrs==expected,"queued preconnect retains the same partition");
  check(lastChannel->info->attrs==attrs&&predictor.mDnsService->calls==1,"queued prefetch identity and existing DNS route retained");
  check(predictor.mPrefetches.empty()&&predictor.mPreconnects.empty()&&predictor.mPreresolves.empty(),"queues consumed exactly once");states++;
  StorageService service;
  check(selectPredictNative(attrs,&service)==NS_OK&&selectLearnNative(attrs,&service)==NS_OK,"predict/learn storage selection succeeds");
  check(service.selected.size()==2&&service.selected[0]==attrs&&service.selected[1]==attrs,"both actual storage-selection blocks preserve full partition");
  for(bool initialized:{false,true})for(bool enabled:{false,true}){
   bool expectedGate=initialized&&enabled&&!privacy;
   check(gatePredictNative(attrs,initialized,enabled)==int(expectedGate)&&gateLearnNative(attrs,initialized,enabled)==int(expectedGate),"actual parent gates suppress private, disabled and uninitialized operations");
  }
 }
 NeckoOriginAttributes attrs;Predictor predictor;failPrincipal=true;
 predictor.PredictForLink(target,source,attrs,verifier);check(predictor.mSpeculativeService->calls.empty(),"principal construction failure must not use default/system partition");
 predictor.mPreconnects.AppendElement(target);check(!predictor.RunPredictions(source,attrs,verifier)&&predictor.mSpeculativeService->calls.empty(),"queued principal failure must not reconnect under default partition");failPrincipal=false;
 predictor.mEnableHoverOnSSL=false;source->scheme="https";predictor.PredictForLink(target,source,attrs,verifier);check(predictor.mSpeculativeService->calls.empty(),"SSL hover suppression retained");source->scheme="http";
 missingLoadInfo=true;check(predictor.Prefetch(target,source,attrs,verifier)==NS_ERROR_UNEXPECTED&&!lastChannel->opened,"missing loadInfo rejected before opening");missingLoadInfo=false;
 setterResult=NS_ERROR_FAILURE;check(predictor.Prefetch(target,source,attrs,verifier)==setterResult&&!lastChannel->opened,"context setter failure propagated before open");setterResult=NS_OK;
 wrongChannel=true;check(predictor.Prefetch(target,source,attrs,verifier)==NS_ERROR_UNEXPECTED&&!lastChannel->opened,"nonHTTP channel rejected");wrongChannel=false;
 createResult=NS_ERROR_FAILURE;check(predictor.Prefetch(target,source,attrs,verifier)==createResult,"channel creation failure propagated");createResult=NS_OK;
 openResult=NS_ERROR_FAILURE;check(predictor.Prefetch(target,source,attrs,verifier)==openResult,"open failure propagated");
 StorageService failedStorage;failedStorage.result=NS_ERROR_FAILURE;
 check(selectPredictNative(attrs,&failedStorage)==NS_ERROR_FAILURE&&selectLearnNative(attrs,&failedStorage)==NS_ERROR_FAILURE,"both storage errors propagate");
 RefPtr<Predictor> cacheability=new Predictor;Predictor::sSelf=cacheability;
 RefPtr<nsILoadContextInfo> info=new nsILoadContextInfo;info->attrs.mUserContextId=7;nsHttpRequestHead request;
 Predictor::UpdateCacheability(source,target,200,request,nullptr,info);
 check(cacheability->cacheabilityContexts.size()==1&&cacheability->cacheabilityContexts[0]==info->attrs,"cacheability preserves actual context");
 Predictor::UpdateCacheability(source,target,200,request,nullptr,nullptr);
 info->attrs.mPrivateBrowsingId=1;Predictor::UpdateCacheability(source,target,200,request,nullptr,info);
 check(cacheability->cacheabilityContexts.size()==1,"missing and private contexts never fall back to shared cacheability partition");Predictor::sSelf=nullptr;
 std::printf("PASS: actual predictor methods %u context states, queues, principal/loadInfo/channel failures and SSL policy\n",states);
}
'''
    return (program.replace('INHERIT', principal).replace('LINK', link)
            .replace('PREFETCH', prefetch).replace('RUN', run)
            .replace('SELECTORS', '\n'.join(selectors)).replace('GATES', '\n'.join(gates))
            .replace('URI_GATE', extract(source, 'IsNullOrHttp('))
            .replace('CACHEABILITY', extract(source, 'Predictor::UpdateCacheability(')))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--old-link-source', type=Path)
    parser.add_argument('--omit-principal-guards', action='store_true')
    parser.add_argument('--omit-context-stamp', action='store_true')
    parser.add_argument('--omit-storage-context', action='store_true')
    args = parser.parse_args()
    source = (ROOT / 'netwerk/base/Predictor.cpp').read_text()
    principal = extract((ROOT / 'caps/BasePrincipal.cpp').read_text(),
                        'PrincipalOriginAttributes::InheritFromNecko(')
    code = identity_program(source, principal,
                            args.old_link_source.read_text() if args.old_link_source else None,
                            args.omit_principal_guards, args.omit_context_stamp,
                            args.omit_storage_context)
    with tempfile.TemporaryDirectory(prefix='bluefox-predictor-context-') as directory:
        cpp = Path(directory) / 'probe.cpp'
        cpp.write_text(code)
        binary = Path(directory) / 'probe'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(cpp), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
