#!/usr/bin/env python3
"""Check actual MP4 box/init ranges and the real caller's byte consumption.

Imports AtomParser, Box framing, MoofParser index traversal and TBM init/recreate
bodies. Containers, byte-order reads, resource storage and metadata decoding are
bounded host adapters. Moof/media decoding aborts if reached; native browser
metadata acceptance is a separate registered regression.
"""
from pathlib import Path
import argparse,importlib.util,runpy,subprocess,tempfile,re
ROOT = Path(__file__).resolve().parents[3]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--source', type=Path)
parser.add_argument('--cxx', default='c++')
parser.add_argument('--sanitize', action='store_true')
args = parser.parse_args()
R = ROOT
extract = runpy.run_path(str(R/'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))['function']
def block(source, name):
    return extract(source, name, inline=True).rstrip()
source=(args.source or R/'dom/media/mediasource/ContainerParser.cpp').read_text()
header=(R/'dom/media/mediasource/ContainerParser.h').read_text()
interval=(R/'dom/media/Intervals.h').read_text()
box_h=(R/'media/libstagefright/binding/include/mp4_demuxer/Box.h').read_text()
box_cpp=(R/'media/libstagefright/binding/Box.cpp').read_text()
byte_h=(R/'media/libstagefright/binding/include/mp4_demuxer/ByteReader.h').read_text()
moof=(R/'media/libstagefright/binding/MoofParser.cpp').read_text()
tbm=(R/'dom/media/mediasource/TrackBuffersManager.cpp').read_text()
adapter='\n#include <algorithm>\n#include <cassert>\n#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <fstream>\n#include <iterator>\n#include <memory>\n#include <optional>\n#include <string>\n#include <utility>\n#include <vector>\n#define MOZ_ASSERT(x,...) assert(x)\n#define NS_ASSERTION(x,...) assert(x)\n#define NS_WARNING(...) ((void)0)\n#define MSE_DEBUG(...) ((void)0)\n#define MSE_DEBUGV(...) ((void)0)\n#define WEBM_DEBUG(...) ((void)0)\n#define NS_LITERAL_CSTRING(x) std::string(x)\n#define RESULT_DETAIL(...) "diagnostic"\n#define Forward std::forward\n#define Move std::move\nusing nsCString=std::string;using nsACString=std::string;\nconst int NS_OK=0,NS_ERROR_NOT_AVAILABLE=-1,NS_ERROR_FAILURE=-2,NS_ERROR_OUT_OF_MEMORY=-3;\nstruct MediaResult {int code;MediaResult(int c,const char* = ""):code(c){}operator int()const{return code;}};\n#define NS_SUCCEEDED(x) (int(x)>=0)\nstruct ReentrantMonitor {explicit ReentrantMonitor(const char*){}};\nstruct ReentrantMonitorAutoEnter {explicit ReentrantMonitorAutoEnter(ReentrantMonitor&){}};\ntemplate<class T>struct nsTArray:std::vector<T>{using std::vector<T>::vector;size_t Length()const{return this->size();}bool IsEmpty()const{return this->empty();}void Clear(){this->clear();}T*Elements(){return this->data();}const T*Elements()const{return this->data();}bool SetLength(size_t n,int){this->resize(n);return true;}void AppendElements(const nsTArray<T>&v){this->insert(this->end(),v.begin(),v.end());}void AppendElements(const T*p,size_t n){this->insert(this->end(),p,p+n);}void AppendElement(const T&t){this->push_back(t);}void InsertElementAt(size_t n,const T&t){this->insert(this->begin()+n,t);}template<class V>uint32_t IndexOfFirstElementGt(const V&v){return std::upper_bound(this->begin(),this->end(),v,[](const V&a,const T&b){return !(b<a)&&b!=a;})-this->begin();}};\nstruct MediaByteBuffer:nsTArray<uint8_t>{};\nstatic const int fallible=0;\ntemplate<class T>struct RefPtr {std::shared_ptr<T>p;RefPtr()=default;RefPtr(T*q):p(q){}RefPtr&operator=(T*q){p.reset(q);return *this;}T*operator->()const{return p.get();}operator T*()const{return p.get();}};\ntemplate<class T>struct Maybe {std::optional<T>p;Maybe()=default;Maybe(const T&t):p(t){}bool isSome()const{return bool(p);}bool isNothing()const{return !p;}explicit operator bool()const{return bool(p);}T&ref(){return *p;}const T&ref()const{return *p;}void reset(){p.reset();}};\ntemplate<class T>Maybe<T>Some(const T&t){return Maybe<T>(t);}\nstruct SourceBufferResource {std::vector<uint8_t>bytes;explicit SourceBufferResource(const nsCString&){}void AppendData(MediaByteBuffer*b){bytes.insert(bytes.end(),b->begin(),b->end());}int64_t GetLength()const{return bytes.size();}void ReadFromCache(char*out,int64_t start,size_t size){assert(start>=0&&size_t(start)+size<=bytes.size());std::memcpy(out,bytes.data()+start,size);}};\n'
adapter=adapter.replace('operator int()const{return code;}','operator int()const{return code;}int Code()const{return code;}').replace('void Clear(){this->clear();}','void Clear(){this->clear();}void RemoveElementsAt(size_t p,size_t n){assert(p+n<=this->size());this->erase(this->begin()+p,this->begin()+p+n);}').replace('struct MediaByteBuffer:nsTArray<uint8_t>{};','struct MediaByteBuffer:nsTArray<uint8_t>{};\n#define MOZ_RELEASE_ASSERT(x,...) assert(x)\n#define NS_WARN_IF(x) (x)\n#define MOZ_IMPLICIT\n#define MOZ_RAII\nstruct ErrorResult {bool Failed()const{return false;}void SuppressException(){}};')
adapter=adapter.replace('struct MediaByteBuffer:nsTArray<uint8_t>{};', 'struct MediaByteBuffer:nsTArray<uint8_t>,std::enable_shared_from_this<MediaByteBuffer>{};')
adapter=adapter.replace('RefPtr(T*q):p(q){}RefPtr&operator=(T*q){p.reset(q);return *this;}', 'static std::shared_ptr<T>hold(T*q){if(!q)return {};if constexpr(std::is_base_of<std::enable_shared_from_this<T>,T>::value){auto old=q->weak_from_this().lock();if(old)return old;}return std::shared_ptr<T>(q);}RefPtr(T*q):p(hold(q)){}RefPtr&operator=(T*q){p=hold(q);return *this;}')
adapter=adapter.replace('int64_t GetLength()const{return bytes.size();}','int64_t GetLength()const{return bytes.size();}void EvictBefore(int64_t,ErrorResult&){}void EvictData(int64_t,int64_t,ErrorResult&){}')
base=block(header,'class ContainerParser').replace('MediaContainerType','nsCString');basecode=source[source.index('ContainerParser::ContainerParser('):source.index('class WebMContainerParser')].replace('MediaContainerType','nsCString')
mp4=block(source,'class MP4ContainerParser').replace('const MediaContainerType&','const nsACString&').replace('MediaContainerType(MEDIAMIMETYPE("video/mp4"))','NS_LITERAL_CSTRING("video/mp4")')

byte_methods='\n'.join(extract(byte_h,n,inline=True)for n in ['size_t Offset()','size_t Remaining() const','uint32_t ReadU32()','uint64_t ReadU64()','const uint8_t* Read(size_t','const uint8_t* Peek(size_t'])
box_ctor=extract(box_cpp,'Box::Box(BoxContext*');box_offset=extract(box_cpp,'BoxOffset(');box_next=extract(box_cpp,'Box::Next() const')
rebuild=extract(moof,'MoofParser::RebuildFragmentedIndex(BoxContext&');first_header=extract(moof,'MoofParser::FirstCompleteMediaHeader()');first_segment=extract(moof,'MoofParser::FirstCompleteMediaSegment()')
# Actual production WAITING dispatch+parse/initialization branch, within a loop.
loop=block(tbm,'TrackBuffersManager::SegmentParserLoop(');start=loop.index('    if (mSourceBufferAttributes->GetAppendState() == AppendState::WAITING_FOR_SEGMENT)');end=loop.index('    if (mSourceBufferAttributes->GetAppendState() == AppendState::PARSING_MEDIA_SEGMENT)');loop=loop[start:end]
init=block(tbm,'TrackBuffersManager::InitializationSegmentReceived(');init=init[:init.index('  CreateDemuxerforMIMEType();')]+'  initialized = true; initCount++;\n}\n'
recreate=block(tbm,'TrackBuffersManager::RecreateParser(').replace('ContainerParser::CreateForMIMEType(mType)', 'new MP4ContainerParser(mType)')
code=adapter+r'''
namespace mozilla {
using ::MediaByteBuffer;using ::RefPtr;
struct BigEndian {static uint32_t readUint32(const void*p){auto b=static_cast<const uint8_t*>(p);return uint32_t(b[0])<<24|uint32_t(b[1])<<16|uint32_t(b[2])<<8|b[3];}static uint64_t readUint64(const void*p){auto b=static_cast<const uint8_t*>(p);return uint64_t(readUint32(b))<<32|readUint32(b+4);}};
template<class T>
INTERVAL;
using MediaByteRange=Interval<int64_t>;
namespace media {template<class T>using Interval=::mozilla::Interval<T>;}
struct MediaByteRangeSet:nsTArray<MediaByteRange>{MediaByteRangeSet&operator+=(const MediaByteRange&r){AppendElement(r);return *this;}const MediaByteRange&LastInterval()const{return back();}};
}
namespace mp4_demuxer {
using namespace mozilla;
ATOM;
class ByteReader {const uint8_t*mPtr;size_t mRemaining,mLength;public:explicit ByteReader(const MediaByteBuffer*b):mPtr(b->Elements()),mRemaining(b->Length()),mLength(b->Length()){}template<class T>bool CanReadType()const{return mRemaining>=sizeof(T);}
BYTE_METHODS
};
class Stream {public:virtual~Stream()=default;virtual bool CachedReadAt(int64_t,void*,size_t,size_t*)=0;};
// Context storage is borrowed for this bounded synchronous probe. Production
// RefPtr lifetime/threads/metadata decoding are not modeled or claimed.
struct BoxContext {Stream*mSource;const MediaByteRangeSet&mByteRanges;BoxContext(Stream*s,const MediaByteRangeSet&r):mSource(s),mByteRanges(r){}};
BOX;
BOX_OFFSET
BOX_CTOR
BOX_NEXT
struct Moof {MediaByteRange mRange,mMdatRange;template<class...T>Moof(T...){std::abort();}bool IsValid()const{std::abort();}void FixRounding(Moof&){std::abort();}};
struct Moofs:nsTArray<Moof>{Moof&LastElement(){return back();}};
struct Ranges:nsTArray<MediaByteRange>{MediaByteRange&LastElement(){return back();}};
struct Composition {int64_t start=0,end=0;bool IsNull()const{return start==end;}};
using Microseconds=int64_t;template<class T>using Interval=Composition;
struct MoofParser {Stream*mSource;int64_t mOffset=0,mLastDecodeTime=0;MediaByteRange mInitRange;int mTrex=0,mMvhd=0,mMdhd=0,mEdts=0,mSinf=0;bool mIsAudio=false;struct Moofs mMoofs;Ranges mMediaRanges;MoofParser(Stream*s,int,bool):mSource(s){}void ParseMoov(Box&){}struct Moofs&Moofs(){return mMoofs;}bool RebuildFragmentedIndex(BoxContext&);bool RebuildFragmentedIndex(const MediaByteRangeSet&r){BoxContext c(mSource,r);return RebuildFragmentedIndex(c);}MediaByteRange FirstCompleteMediaHeader();MediaByteRange FirstCompleteMediaSegment();Composition GetCompositionRange(const MediaByteRangeSet&){return {};}};
REBUILD
FIRST_HEADER
FIRST_SEGMENT
}
namespace mozilla {
class MP4Stream:public mp4_demuxer::Stream {SourceBufferResource*mResource;public:explicit MP4Stream(SourceBufferResource*r):mResource(r){}bool CachedReadAt(int64_t at,void*out,size_t n,size_t*read)override{if(at<0||uint64_t(at)>mResource->bytes.size())return false;*read=std::min(n,mResource->bytes.size()-size_t(at));std::memcpy(out,mResource->bytes.data()+at,*read);return true;}};
template<class T>using nsAutoPtr=::RefPtr<T>;
BASE;
BASECODE
MP4;
enum class AppendState {WAITING_FOR_SEGMENT,PARSING_INIT_SEGMENT,PARSING_MEDIA_SEGMENT};
struct Attributes {AppendState state=AppendState::WAITING_FOR_SEGMENT;AppendState GetAppendState()const{return state;}};
struct TrackBuffersManager {RefPtr<MediaByteBuffer>mInputBuffer;RefPtr<MP4ContainerParser>mParser;RefPtr<SourceBufferResource>mCurrentInputBuffer;nsCString mType="video/mp4";Attributes attributes;Attributes*mSourceBufferAttributes=&attributes;bool mFirstInitializationSegmentReceived=false,mNewMediaSegmentStarted=false;uint64_t mProcessedInput=0;RefPtr<MediaByteBuffer>mInitData;bool rejected=false,initialized=false;unsigned needMore=0,initCount=0;TrackBuffersManager():mParser(new MP4ContainerParser("video/mp4")){}bool OnTaskQueue(){return true;}void SetAppendState(AppendState s){attributes.state=s;}void RecreateParser(bool);void RejectAppend(MediaResult,const char*){rejected=true;}void NeedMoreData(){needMore++;}void InitializationSegmentReceived();void complete(){mInitData=mParser->InitData();mFirstInitializationSegmentReceived=true;RecreateParser(true);SetAppendState(AppendState::WAITING_FOR_SEGMENT);}void feed(const uint8_t*p,size_t n){if(!mInputBuffer)mInputBuffer=new MediaByteBuffer;mInputBuffer->AppendElements(p,n);process();}void process(){if(!mInputBuffer||mInputBuffer->IsEmpty())return;while(true){
LOOP
std::abort();}}
};
void
INIT
void
RECREATE
}
static bool finishInit(mozilla::TrackBuffersManager& driver, unsigned expected) {
 for(unsigned tries=0; driver.initialized && tries<4; tries++) {
  driver.initialized=false;driver.complete();
  if(driver.mInputBuffer&&!driver.mInputBuffer->IsEmpty())driver.process();
 }
 return !driver.rejected&&driver.initCount==expected&&(!driver.mInputBuffer||driver.mInputBuffer->IsEmpty());
}
int main(int argc,char**argv){
 std::ifstream file(argv[1],std::ios::binary);std::vector<uint8_t>bytes((std::istreambuf_iterator<char>(file)),{});assert(bytes.size()>100);
 uint32_t prefix=mozilla::BigEndian::readUint32(bytes.data());assert(prefix<bytes.size());unsigned checks=0,failures=0;
 auto verify=[&](bool pass,const char* label,mozilla::TrackBuffersManager&d,unsigned expected){checks++;bool result=pass&&finishInit(d,expected);if(!result){failures++;std::fprintf(stderr,"FAIL %s parsed=%llu initCount=%u remaining=%zu\n",label,(unsigned long long)d.mProcessedInput,d.initCount,d.mInputBuffer?d.mInputBuffer->Length():0);}};
 {mozilla::TrackBuffersManager d;d.feed(bytes.data(),bytes.size());verify(true,"ordinary complete init",d,1);}
 for(size_t split:{size_t(prefix+4),size_t(prefix+8),size_t(prefix+72)}){mozilla::TrackBuffersManager d;d.feed(bytes.data(),split);bool pending=!d.initialized&&!d.rejected;d.feed(bytes.data()+split,bytes.size()-split);verify(pending,"split moov header/body",d,1);}
 {mozilla::TrackBuffersManager d;std::vector<uint8_t>joined(bytes);joined.insert(joined.end(),bytes.begin(),bytes.end());d.feed(joined.data(),joined.size());verify(true,"adjacent complete init segments",d,2);}
 {mozilla::TrackBuffersManager d;d.feed(bytes.data(),prefix);bool pending=!d.initialized&&!d.rejected;d.feed(bytes.data(),bytes.size());verify(pending,"ftyp prefix followed by complete init",d,1);}
 {mozilla::TrackBuffersManager d;const uint8_t freebox[]={0,0,0,8,'f','r','e','e'};d.feed(freebox,sizeof(freebox));bool pending=!d.initialized&&!d.rejected;d.feed(bytes.data(),bytes.size());verify(pending,"ignored free box before init",d,1);}
 if(failures)return 41;
 std::printf("PASS actual MP4 atom/box/init-range and caller prefix checks=%u\n",checks);
}
'''
values={'INTERVAL':block(interval,'class Interval\n'),'ATOM':block((R/'media/libstagefright/binding/include/mp4_demuxer/AtomType.h').read_text(),'class AtomType'),'BYTE_METHODS':byte_methods,'BOX':block(box_h,'class Box\n'),'BOX_OFFSET':box_offset,'BOX_CTOR':box_ctor,'BOX_NEXT':box_next,'REBUILD':rebuild,'FIRST_HEADER':first_header,'FIRST_SEGMENT':first_segment,'BASE':base,'BASECODE':basecode,'MP4':mp4,'LOOP':loop,'INIT':init,'RECREATE':recreate}
for token,value in values.items():code=re.sub(r'(?m)^'+token+r'(;?)$',lambda match:value+match.group(1),code)
with tempfile.TemporaryDirectory(prefix='ff54-real-mp4-range-') as temp:
    q=Path(temp);(q/'probe.cpp').write_text(code)
    command=[args.cxx,'-std=c++17']
    if args.sanitize:
        command += ['-fsanitize=address,undefined','-fno-omit-frame-pointer']
    subprocess.run(command+[str(q/'probe.cpp'),'-o',str(q/'probe')],check=True)
    raise SystemExit(subprocess.run([str(q/'probe'),str(R/'dom/media/mediasource/test/bipbop/bipbop_videoinit.mp4')]).returncode)
