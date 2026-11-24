#!/usr/bin/env python3
"""Exercise actual Theora initialization, display validation and target selection.

Codec allocation and Mozilla containers use bounded adapters. This checks the
state transition after rejected metadata; it does not claim native decoding.
"""
import argparse
from pathlib import Path
import re
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--cxx', default='c++')
    args = parser.parse_args()
    extract = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))['function']
    codec = (ROOT / 'dom/media/ogg/OggCodecState.cpp').read_text()
    source = (args.source or ROOT / 'dom/media/ogg/OggDemuxer.cpp').read_text()
    utils = (ROOT / 'dom/media/VideoUtils.cpp').read_text()
    setup = extract(source, 'OggDemuxer::SetupTargetTheora(')
    init = extract(codec, 'TheoraState::Init()')
    deactivate = extract((ROOT/'dom/media/ogg/OggCodecState.h').read_text(), 'void Deactivate()', inline=True)
    region = extract(utils, 'IsValidVideoRegion(')
    scale = extract(utils, 'void ScaleDisplayByAspectRatio(', inline=True)
    condition = extract(utils, 'static int32_t ConditionDimension(', inline=True)
    xiph = extract((ROOT/'dom/media/XiphExtradata.cpp').read_text(), 'bool XiphHeadersToExtradata(', inline=True)
    limits = (ROOT/'dom/media/VideoLimits.h').read_text()
    width = re.search(r'static const int32_t MAX_VIDEO_WIDTH = \d+;', limits).group()
    height = re.search(r'static const int32_t MAX_VIDEO_HEIGHT = \d+;', limits).group()
    dimension = re.search(r'MAX_DIMENSION = \d+', (ROOT/'gfx/layers/ImageContainer.h').read_text()).group()
    code = r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
WIDTH
HEIGHT
struct PlanarYCbCrImage { enum { DIMENSION }; };
struct nsIntSize {int32_t width,height;nsIntSize(int32_t w=0,int32_t h=0):width(w),height(h){}};
struct nsIntRect {int32_t x,y,width,height;nsIntRect(int32_t xx=0,int32_t yy=0,int32_t w=0,int32_t h=0):x(xx),y(yy),width(w),height(h){} int32_t XMost()const{return x+width;}int32_t YMost()const{return y+height;}};
static float NS_round(float v){return std::floor(v+0.5f);}
CONDITION
SCALE
REGION
template<class T>struct nsTArray {std::vector<T> values;size_t Length()const{return values.size();}T operator[](size_t i)const{return values[i];}void AppendElement(T v){values.push_back(v);}void AppendElements(const T* data,size_t n){values.insert(values.end(),data,data+n);}};
using MediaByteBuffer=nsTArray<uint8_t>;
XIPH
struct CodecInfo {uint32_t aspect_numerator=1,aspect_denominator=1,frame_width=16,frame_height=16,pic_x=0,pic_y=0,pic_width=16,pic_height=16;};
static void* th_decode_alloc(CodecInfo*,void*){return reinterpret_cast<void*>(1);}
struct TheoraState {bool mActive=true,mDoneReadingHeaders=true;CodecInfo mInfo;float mPixelAspectRatio=0;void* mCtx=nullptr;void* mSetup=nullptr;uint32_t mSerial=17;unsigned resets=0;void Reset(){resets++;}DEACTIVATE bool Init();};
INIT
struct VideoInfo {std::string mMimeType;nsIntSize mDisplay,mImage;MediaByteBuffer bytes;MediaByteBuffer* mCodecSpecificConfig=&bytes;nsIntRect rect;void SetImageRect(nsIntRect p){rect=p;}};
struct OggHeaders {nsTArray<const unsigned char*>mHeaders;nsTArray<size_t>mHeaderLens;};
struct OggDemuxer {TheoraState* mTheoraState=nullptr;uint32_t mTheoraSerial=0;CodecInfo mTheoraInfo;struct {VideoInfo mVideo;}mInfo;void SetupTargetTheora(TheoraState*,OggHeaders&);};
SETUP
static void check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(41);}}
int main(){
  unsigned char header=1;OggHeaders headers;for(int i=0;i<3;i++){headers.mHeaders.AppendElement(&header);headers.mHeaderLens.AppendElement(1);}
  unsigned cases=0;
  for(auto ratio:{std::pair<uint32_t,uint32_t>(1,1),{0,1},{1,0},{2,1},{1,2},{0xffffff,1},{1,0xffffff}}){
    TheoraState state;state.mInfo.aspect_numerator=ratio.first;state.mInfo.aspect_denominator=ratio.second;
    check(state.Init(),"valid codec/frame is accepted before display selection");OggDemuxer demux;
    demux.SetupTargetTheora(&state,headers);
    bool valid=ratio.first!=0xffffff&&ratio.second!=0xffffff;
    check(bool(demux.mTheoraState)==valid,"target selected only for valid scaled display");
    check(state.mActive==valid,"rejected display deactivates codec state");
    if(!valid)check(state.resets==1,"rejected target clears packet state");
    else {
      check(demux.mInfo.mVideo.mDisplay.width==(ratio.first==2?32:16)&&demux.mInfo.mVideo.mDisplay.height==(ratio.second==2?32:16),"exact accepted aspect-scaled display");
      check(demux.mInfo.mVideo.mImage.width==16&&demux.mInfo.mVideo.mImage.height==16&&demux.mInfo.mVideo.rect.width==16&&demux.mInfo.mVideo.rect.height==16&&demux.mTheoraSerial==17,"accepted frame/picture/serial retained");
      check(demux.mInfo.mVideo.bytes.Length()==6&&demux.mInfo.mVideo.bytes[0]==2,"valid three-header codec data retained");
    }
    cases++;
  }
  TheoraState state;check(state.Init(),"valid codec for header failure control");OggHeaders empty;OggDemuxer demux;
  demux.SetupTargetTheora(&state,empty);
  check(!demux.mTheoraState&&!state.mActive,"failed codec configuration deactivates unselected state");
  std::printf("PASS actual Theora target transitions cases=%u plus codec-config failure control\n",cases);
}
'''
    for token, value in [('WIDTH', width), ('HEIGHT', height), ('DIMENSION', dimension),
                         ('CONDITION', condition), ('SCALE', scale), ('REGION', region),
                         ('XIPH', xiph), ('DEACTIVATE', deactivate), ('INIT', init), ('SETUP', setup)]:
        code = code.replace(token, value)
    with tempfile.TemporaryDirectory(prefix='ff54-theora-target-') as temporary:
        path = Path(temporary);(path/'probe.cpp').write_text(code)
        subprocess.run([args.cxx, '-std=c++11', str(path/'probe.cpp'), '-o', str(path/'probe')],check=True)
        subprocess.run([str(path/'probe')],check=True)


if __name__ == '__main__':
    main()
