#!/usr/bin/env python3
"""Exercise actual XHR local-file bodies with bounded stream/channel adapters.

Promise scheduling, filesystem security and event dispatch need the registered
native chrome regression; these adapters do not certify those subsystems.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def body(source, entry):
    start = source.index('{', source.index(entry))
    depth = 0
    for end in range(start, len(source)):
        depth += (source[end] == '{') - (source[end] == '}')
        if not depth:
            return source[start:end + 1]
    raise ValueError(entry)


COMMON = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
using nsresult=int;
constexpr int NS_OK=0,NS_ERROR_FAILURE=-1,NS_ERROR_FILE_ALREADY_EXISTS=-2,NS_ERROR_UNEXPECTED=-3;
static bool NS_FAILED(int v){return v<0;}static bool NS_SUCCEEDED(int v){return v>=0;}
#define MOZ_ASSERT(...) do{}while(0)
#define NS_ASSERTION(...) do{}while(0)
#define NS_ENSURE_ARG_POINTER(v) do{if(!(v))return NS_ERROR_FAILURE;}while(0)
#define NS_ENSURE_SUCCESS(v,r) do{if(NS_FAILED(v))return r;}while(0)
#define NS_WARN_IF(v) (v)
static unsigned checks=0;
static void check(bool value,const char* text){checks++;if(!value){std::fprintf(stderr,"FAIL %s\n",text);std::exit(1);}}
struct nsISupports{};
struct nsIFile{int64_t size=123;int result=NS_OK;int GetFileSize(int64_t* value){*value=size;return result;}};
struct nsIRequest{bool local=true;int fileResult=NS_OK,canceled=99;nsIFile file;int GetFile(nsIFile** result){*result=&file;return fileResult;}int Cancel(int status){canceled=status;return NS_OK;}};
using nsIFileChannel=nsIRequest;
static nsIRequest* do_QueryInterface(nsIRequest* request){return request->local?request:nullptr;}
template<class T>struct nsCOMPtr{T* p=nullptr;operator T*()const{return p;}T* operator->()const{return p;}nsCOMPtr(){}nsCOMPtr(T* value):p(value){}void forget(T** target){*target=p;p=nullptr;}};
template<class T>T** getter_AddRefs(nsCOMPtr<T>& p){return &p.p;}
struct ErrorResult{int code=NS_OK;bool Failed(){return NS_FAILED(code);}int StealNSResult(){return code;}};
struct Blob{uint64_t GetSize(ErrorResult&){return 123;}};
struct EmptyBody{bool IsEmpty(){return true;}};
struct nsIInputStream{
 int result=NS_OK;unsigned calls=0;
 int ReadSegments(nsresult(*reader)(nsIInputStream*,void*,const char*,uint32_t,uint32_t,uint32_t*),void* closure,uint32_t count,uint32_t* total){calls++;if(NS_FAILED(result))return result;return reader(this,closure,"data",0,count,total);}
};
enum class XMLHttpRequestResponseType{Blob,Moz_blob,Text};
enum class State{unsent,opened,headers_received,loading,done};
namespace XMLHttpRequestBinding{static void ClearCachedResponseTextValue(void*){}}
@HELPERS@
struct XMLHttpRequestMainThread{
 nsIRequest* mChannel=nullptr;nsCOMPtr<nsISupports> mContext;
 XMLHttpRequestResponseType mResponseType=XMLHttpRequestResponseType::Blob;
 State mState=State::headers_received;
 bool mFlagSend=true,mFlagAborted=false,mFlagTimedOut=false,mFlagSynchronous=false,mFlagSyncLooping=true;
 bool mProgressSinceLastProgressEvent=false,mProgressTimerIsActive=false,mErrorLoad=false;
 int* mBlobStorage=nullptr;int* mBlobSet=nullptr;EmptyBody mResponseBody;
 uint64_t mDataAvailable=0,mLoadTransferred=0,mLoadTotal=0;unsigned normalReads=0,done=0,created=0;int creationResult=NS_OK;
 Blob* mResponseBlob=nullptr;Blob* mDOMBlob=nullptr;
 bool CreateDOMBlob(nsIRequest* request){if(!request->local)return false;static Blob blob;mDOMBlob=&blob;return true;}
 void ChangeState(State state){mState=state;}
 void ChangeStateToDone(){done++;mState=State::done;mFlagSend=false;mFlagSyncLooping=false;}
 void StartProgressEventTimer(){mProgressTimerIsActive=true;}
 enum class ProgressEventType{progress};
 static void DispatchProgressEvent(void*,ProgressEventType,uint64_t,uint64_t){}
 static int StreamReaderFunc(nsIInputStream*,void* closure,const char*,uint32_t,uint32_t count,uint32_t* total){static_cast<XMLHttpRequestMainThread*>(closure)->normalReads++;*total=count;return NS_OK;}
 int CreateResponseBlobFromFile(nsIRequest*,nsIFile*){created++;return creationResult;}
 int OnDataAvailable(nsIRequest* request,nsISupports* ctxt,nsIInputStream* inStr,uint64_t sourceOffset,uint32_t count) @DATA@
 void LocalFileToBlobCompleted(nsIRequest* aRequest,Blob* aBlob) @COMPLETE@
 struct StopResult{int status;bool waiting;bool sync;};
 StopResult StopLocalDecision(nsIRequest* request,nsresult status){
  @STOP@
  if(!waitingForLocalFileCreation)mFlagSyncLooping=false;
  return {status,waitingForBlobCreation,mFlagSyncLooping};
 }
};
int main(){
 for(auto type:{XMLHttpRequestResponseType::Blob,XMLHttpRequestResponseType::Moz_blob,XMLHttpRequestResponseType::Text})for(bool local:{false,true}){
  nsIRequest request;request.local=local;nsIInputStream stream;XMLHttpRequestMainThread xhr;xhr.mChannel=&request;xhr.mResponseType=type;
  int result=xhr.OnDataAvailable(&request,nullptr,&stream,0,4);
  check(result==NS_OK&&stream.calls==1,"stream chunk is consumed once");
  bool fast=local&&type!=XMLHttpRequestResponseType::Text;
  check(fast?(request.canceled==NS_ERROR_FILE_ALREADY_EXISTS&&NS_FAILED(request.canceled)):(request.canceled==99),"only local Blob fast path cancels, always with an error");
  check(xhr.normalReads==(fast?0u:1u),"local fast path avoids buffering while other paths retain real reader");
  check(xhr.mDataAvailable==(fast?123u:4u),"file and ordinary data sizes preserved");
 }
 for(int which:{0,1,2}){
  nsIRequest request;nsIInputStream stream;XMLHttpRequestMainThread xhr;xhr.mChannel=&request;
  if(which==0)request.fileResult=NS_ERROR_FAILURE;
  if(which==1)request.file.size=-1;
  if(which==2)stream.result=NS_ERROR_FAILURE;
  check(NS_FAILED(xhr.OnDataAvailable(&request,nullptr,&stream,0,4))&&request.canceled==99,"lookup/negative size/read errors never signal successful fast cancellation");
 }
 for(bool same:{false,true})for(bool send:{false,true})for(bool aborted:{false,true})for(bool timedOut:{false,true})for(bool validBlob:{false,true}){
  nsIRequest current,old;Blob blob;int storage=1;XMLHttpRequestMainThread xhr;xhr.mChannel=&current;xhr.mFlagSend=send;xhr.mFlagAborted=aborted;xhr.mFlagTimedOut=timedOut;xhr.mBlobStorage=&storage;
  bool accept=same&&send&&!aborted&&!timedOut;
  xhr.LocalFileToBlobCompleted(same?&current:&old,validBlob?&blob:nullptr);
  check(xhr.done==(accept?1u:0u),"completion ignores stale, aborted, timed-out and already finished requests");
  check(accept?(xhr.mBlobStorage==nullptr&&xhr.mResponseBlob==(validBlob?&blob:nullptr)):(xhr.mBlobStorage==&storage&&xhr.mResponseBlob==nullptr),"only matching live request publishes response");
  check(xhr.mErrorLoad==(accept&&!validBlob),"failed conversion marks network error instead of successful null response");
 }
 for(bool local:{false,true})for(int status:{NS_OK,NS_ERROR_FILE_ALREADY_EXISTS,NS_ERROR_FAILURE})for(int failure:{0,1,2}){
  nsIRequest request;request.local=local;if(failure==1)request.fileResult=NS_ERROR_FAILURE;
  XMLHttpRequestMainThread xhr;xhr.mChannel=&request;if(failure==2)xhr.creationResult=NS_ERROR_FAILURE;
  auto stop=xhr.StopLocalDecision(&request,status);
  bool candidate=status==NS_OK||status==NS_ERROR_FILE_ALREADY_EXISTS;bool waiting=candidate&&local&&failure==0;
  check(stop.waiting==waiting&&stop.sync==waiting,"local File Promise alone defers completion and synchronous loop exit");
  check(xhr.created==((candidate&&local&&failure!=1)?1u:0u),"only successfully authorized local file channels start conversion");
  check(waiting?stop.status==NS_OK:(!candidate||!local?stop.status==status:NS_FAILED(stop.status)),"own cancellation normalizes only after conversion starts; failures remain errors");
 }
 std::printf("PASS %u actual XHR local-file body/decision checks; bounded adapters\n",checks);
}
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source-ref', help='Use an earlier OnDataAvailable body for a negative control')
    parser.add_argument('--omit-stale-guard', action='store_true')
    args = parser.parse_args()
    source = (ROOT / 'dom/xhr/XMLHttpRequestMainThread.cpp').read_text()
    data_source = subprocess.check_output(['git', 'show', args.source_ref + ':dom/xhr/XMLHttpRequestMainThread.cpp'], cwd=ROOT, text=True) if args.source_ref else source
    start = source.index('nsresult\nGetLocalFileFromChannel(')
    end = source.index('class FileCreationHandler', start)
    stop_start = source.index('  bool waitingForBlobCreation = false;', source.index('XMLHttpRequestMainThread::OnStopRequest('))
    stop_end = source.index('\n  if (NS_SUCCEEDED(status) &&', stop_start)
    completed = body(source, 'XMLHttpRequestMainThread::LocalFileToBlobCompleted(')
    if args.omit_stale_guard:
        completed = completed.replace('if (aRequest != mChannel || !mFlagSend || mFlagAborted || mFlagTimedOut)', 'if (false)')
    program = COMMON.replace('@HELPERS@', source[start:end]).replace('@DATA@', body(data_source, 'XMLHttpRequestMainThread::OnDataAvailable(')).replace('@COMPLETE@', completed).replace('@STOP@', source[stop_start:stop_end])
    with tempfile.TemporaryDirectory(prefix='bluefox54-xhr-file-') as directory:
        cpp = Path(directory) / 'probe.cpp'
        binary = Path(directory) / 'probe'
        cpp.write_text(program)
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(cpp), '-o', str(binary)], check=True)
        return subprocess.run([str(binary)]).returncode


if __name__ == '__main__':
    raise SystemExit(main())
