#!/usr/bin/env python3
"""Run real nestegg parsing/accessors and the actual WebM crypto update block.

Mozilla ownership/array containers use bounded host adapters. This checks demux
metadata and encrypted keyframe selection, not native playback or decryption.
"""
import argparse
import os
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def element(tag, data):
    tag = tag.to_bytes((tag.bit_length() + 7) // 8, 'big')
    width = next(n for n in range(1, 9) if len(data) < (1 << (7 * n)) - 1)
    return tag + ((1 << (7 * width)) | len(data)).to_bytes(width, 'big') + data


def integer(tag, value):
    return element(tag, value.to_bytes(max(1, (value.bit_length() + 7) // 8), 'big'))


def webm(signal, partitions, size):
    header = element(0x1a45dfa3, integer(0x4286, 1) + integer(0x42f7, 1) +
                     integer(0x42f2, 4) + integer(0x42f3, 8) + element(0x4282, b'webm') +
                     integer(0x4287, 2) + integer(0x4285, 2))
    encryption = element(0x5035, integer(0x47e1, 5) + element(0x47e2, b'key') +
                         element(0x47e7, integer(0x47e8, 1)))
    track = element(0xae, integer(0xd7, 1) + integer(0x73c5, 1) + integer(0x83, 1) +
                    element(0x86, b'V_VP8') + element(0xe0, integer(0xb0, 16) + integer(0xba, 16)) +
                    element(0x6d80, element(0x6240, integer(0x5031, 0) +
                                            integer(0x5032, 1) + integer(0x5033, 1) + encryption)))
    payload = bytes(i % 251 for i in range(size))
    crypto = bytes([signal])
    if signal & 1:
        crypto += bytes(range(0x10, 0x18))
        if signal & 2:
            crypto += bytes([len(partitions)]) + b''.join(p.to_bytes(4, 'big') for p in partitions)
    block = element(0xa3, b'\x81\x00\x00\x80' + crypto + payload)
    segment = element(0x1549a966, integer(0x2ad7b1, 1000000)) + element(0x1654ae6b, track)
    segment += element(0x1f43b675, integer(0xe7, 0) + block)
    return header + element(0x18538067, segment)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--cxx', default='c++')
    parser.add_argument('--sanitize', action='store_true')
    args = parser.parse_args()
    source = (args.source or ROOT / 'dom/media/webm/WebMDemuxer.cpp').read_text()
    extract = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))['function']
    at = source.index('WebMDemuxer::GetNextPacket(')
    keyframe = extract(source[at:], 'if (packetEncryption == NESTEGG_PACKET_HAS_SIGNAL_BYTE_ENCRYPTED', inline=True)
    crypto = extract(source[at:], 'if (packetEncryption == NESTEGG_PACKET_HAS_SIGNAL_BYTE_UNENCRYPTED', inline=True)
    media = (ROOT / 'dom/media/MediaData.h').read_text()
    classes = extract(media, 'class CryptoTrack', inline=True) + ';\n' + extract(media, 'class CryptoSample', inline=True) + ';\n'
    cases = [('clear', 0, [], 8), ('encrypted', 1, [], 8),
             ('part-zero', 3, [], 8), ('part-odd', 3, [2], 8),
             ('part-even', 3, [2, 4], 8), ('part-leading', 3, [0, 3, 6], 8),
             ('part-equal', 3, [0, 0, 8, 8], 8), ('part-last', 3, [8], 8),
             ('part-max-count', 3, [0] * 255, 8),
             ('part-large-clear', 3, [131071], 131075), ('clear-large', 0, [], 131075),
             ('bad-order', 3, [3, 2], 8), ('bad-range', 3, [9], 8)]
    case_code = '\n'.join('  run("%s.webm",%d,%d,%s,{%s});' % (
        name, signal, size, 'false' if name.startswith('bad-') else 'true',
        ','.join(map(str, offsets))) for name, signal, offsets, size in cases)
    code = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>
#include "nestegg.h"
using nsCString=std::string;
template<class T> struct nsTArray {
  std::vector<T> values;
  void AppendElement(T value){values.push_back(value);}
  void AppendElements(const T* data,size_t count){values.insert(values.end(),data,data+count);}
  size_t Length()const{return values.size();}
};
CLASSES
struct MediaRawDataWriter { CryptoSample& mCrypto; explicit MediaRawDataWriter(CryptoSample& c):mCrypto(c){} };
struct Sample { CryptoSample crypto; MediaRawDataWriter* CreateWriter(){return new MediaRawDataWriter(crypto);} };
template<class T> using nsAutoPtr=std::unique_ptr<T>;
struct Holder { nestegg_packet* packet; nestegg_packet* Packet(){return packet;} };
#define NS_ERROR_DOM_MEDIA_DEMUXER_ERR -7
#define MOZ_ASSERT(...) assert(__VA_ARGS__)
static void check(bool ok,const char* message){if(!ok){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(41);}}
struct Input { std::vector<unsigned char> bytes; size_t offset=0; };
static int read(void* out,size_t length,void* data){auto& in=*static_cast<Input*>(data);if(length>in.bytes.size()-in.offset)return 0;std::memcpy(out,in.bytes.data()+in.offset,length);in.offset+=length;return 1;}
static int seek(int64_t offset,int whence,void* data){auto& in=*static_cast<Input*>(data);int64_t base=whence==NESTEGG_SEEK_SET?0:whence==NESTEGG_SEEK_CUR?in.offset:in.bytes.size();if(offset < -base || uint64_t(base+offset)>in.bytes.size())return -1;in.offset=base+offset;return 0;}
static int64_t tell(void* data){return static_cast<Input*>(data)->offset;}
static bool selectKeyframe(Holder* holder,int packetEncryption,bool& peeked){bool isKeyframe=false;
KEYFRAME
else {peeked=true;}
return isKeyframe;}
static int update(Holder* holder,Sample* sample,size_t length,int packetEncryption){
CRYPTO
return 0;}
static std::string folder;
static unsigned checks=0;
static void run(const char* name,int signal,size_t length,bool valid,std::vector<uint32_t> offsets){
  std::ifstream file(folder+"/"+name,std::ios::binary);Input in;
  in.bytes.assign(std::istreambuf_iterator<char>(file),{});check(!in.bytes.empty(),"fixture present");
  nestegg_io io={read,seek,tell,&in};nestegg* context=nullptr;
  check(nestegg_init(&context,io,nullptr,-1)==0,"real nestegg accepts generated WebM metadata");
  nestegg_packet* packet=nullptr;check(nestegg_read_packet(context,&packet)==1,"real nestegg parses complete encrypted block");
  unsigned char* bytes=nullptr;size_t actual=0;check(nestegg_packet_data(packet,0,&bytes,&actual)==0&&actual==length,"real parser removes exactly encryption header bytes");
  for(size_t i=0;i<length;i++)check(bytes[i]==i%251,"payload offset/bytes preserved");
  Holder holder={packet};int encryption=nestegg_packet_encryption(packet);
  check(encryption==(signal==0?NESTEGG_PACKET_HAS_SIGNAL_BYTE_UNENCRYPTED:signal==1?NESTEGG_PACKET_HAS_SIGNAL_BYTE_ENCRYPTED:NESTEGG_PACKET_HAS_SIGNAL_BYTE_PARTITIONED),"actual packet encryption classification");
  bool peeked=false;bool keyframe=selectKeyframe(&holder,encryption,peeked);
  check(signal==0?peeked:(!peeked&&keyframe),"encrypted and partitioned packets use container keyframe without codec peek");
  Sample sample;int result=update(&holder,&sample,length,encryption);
  check(valid?result==0:result==NS_ERROR_DOM_MEDIA_DEMUXER_ERR,"malformed partitions use demux error, not accepted sample");
  if(valid){
    auto& c=sample.crypto;check(c.mValid,"crypto marked valid");
    check(c.mPlainSizes.Length()==c.mEncryptedSizes.Length(),"paired CENC subsample arrays");
    if(signal){check(c.mIVSize==8&&c.mIV.Length()==16,"64-bit WebM IV padded to 128 bits");for(unsigned i=0;i<16;i++)check(c.mIV.values[i]==(i<8?0x10+i:0),"actual IV prefix and padding");}
    else check(c.mIVSize==0&&c.mIV.Length()==0,"clear packet has no IV");
    size_t position=0;
    for(size_t i=0;i<c.mPlainSizes.Length();i++){
      for(unsigned kind=0;kind<2;kind++){
        size_t size=kind?c.mEncryptedSizes.values[i]:c.mPlainSizes.values[i];
        check(size<=length-position,"subsample length stays in actual payload");
        for(size_t j=0;j<size;j++){
          bool expected=signal==1;
          if(signal==3)expected=(std::upper_bound(offsets.begin(),offsets.end(),position+j)-offsets.begin())%2;
          check(expected==bool(kind),"clear/encrypted byte coverage matches actual partition offsets");
        }
        position+=size;
      }
    }
    check(position==length,"exact clear+encrypted sum equals actual payload");
  }
  nestegg_free_packet(packet);nestegg_destroy(context);checks++;
}
int main(int argc,char** argv){check(argc==2,"fixture directory");folder=argv[1];
CASES
std::printf("PASS real-nestegg WebM crypto cases=%u\n",checks);}
'''.replace('CLASSES', classes).replace('KEYFRAME', keyframe).replace('CRYPTO', crypto).replace('CASES', case_code)
    with tempfile.TemporaryDirectory(prefix='ff54-webm-crypto-') as temporary:
        path = Path(temporary); include = path / 'include/nestegg'; include.mkdir(parents=True)
        (include / 'nestegg.h').symlink_to(ROOT / 'media/libnestegg/include/nestegg.h')
        for name, signal, offsets, length in cases:
            (path / (name + '.webm')).write_bytes(webm(signal, offsets, length))
        (path / 'probe.cpp').write_text(code)
        flags = ['-fsanitize=address,undefined', '-fno-omit-frame-pointer'] if args.sanitize else []
        subprocess.run([args.cc, '-std=c99', *flags, '-I'+str(path/'include'), '-c', str(ROOT/'media/libnestegg/src/nestegg.c'), '-o', str(path/'nestegg.o')], check=True)
        subprocess.run([args.cxx, '-std=c++17', *flags, '-I'+str(ROOT/'media/libnestegg/include'), str(path/'probe.cpp'), str(path/'nestegg.o'), '-o', str(path/'probe')], check=True)
        env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
        subprocess.run([str(path/'probe'), str(path)], check=True, env=env)


if __name__ == '__main__':
    main()
