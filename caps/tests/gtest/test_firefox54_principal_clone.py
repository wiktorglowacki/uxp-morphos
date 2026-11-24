#!/usr/bin/env python3
"""Exercise production null-principal clone branches with bounded stream adapters.

The clone transport and attribute/URI services are host adapters. Actual generated
IPDL constructors and XPCOM trust validation require the separate native build.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def function(source, name):
    start = source.index('static bool\n' + name + '(')
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    args = parser.parse_args()
    source = (args.source or ROOT / 'caps/nsJSPrincipals.cpp').read_text()
    read = source.split('} else if (aTag == SCTAG_DOM_NULL_PRINCIPAL) {', 1)[1].split(
        '} else if (aTag == SCTAG_DOM_EXPANDED_PRINCIPAL)', 1)[0]
    write = source.split('if (aInfo.type() == PrincipalInfo::TNullPrincipalInfo) {', 1)[1].split(
        '\n    }', 1)[0]
    code = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
struct String:std::string {
 using std::string::string; String(std::string s):std::string(s){} const char* get()const{return c_str();}
 uint32_t Length()const{return size();} bool IsEmpty()const{return empty();}
 bool SetLength(size_t n,int){resize(n);return true;}
 char* BeginWriting(){return data();}
};
using nsCString=String;using nsACString=String;using nsAutoCString=String;
static String EmptyCString(){return {};}
constexpr int fallible=0;constexpr uint32_t SCTAG_DOM_NULL_PRINCIPAL=7;
struct PrincipalOriginAttributes {
 String suffix;
 bool PopulateFromSuffix(const String& s){if(!s.empty() && s[0]!='^')return false;suffix=s;return true;}
 void CreateSuffix(String& s)const{s=suffix;}
};
struct NullPrincipalInfo {
 PrincipalOriginAttributes a;String s;
 // Default permits an old constructor control to compile; the real new IPDL
 // constructor has two mandatory arguments, checked by the SDK compile.
 NullPrincipalInfo(PrincipalOriginAttributes attrs={},String spec={}):a(attrs),s(spec){}
 const PrincipalOriginAttributes& attrs()const{return a;}const String& spec()const{return s;}
};
using PrincipalInfo=NullPrincipalInfo;
struct nsNullPrincipal {
 PrincipalOriginAttributes a;
 static std::shared_ptr<nsNullPrincipal> Create(PrincipalOriginAttributes attrs){return std::make_shared<nsNullPrincipal>(nsNullPrincipal{attrs});}
};
template<class T>using RefPtr=std::shared_ptr<T>;
static int PrincipalToPrincipalInfo(RefPtr<nsNullPrincipal> p,PrincipalInfo* out){static int id=0;*out={p->a,String("moz-nullprincipal:{legacy-"+std::to_string(++id)+"}")};return 0;}
#define NS_SUCCEEDED(x) ((x)==0)
struct JSStructuredCloneWriter {std::vector<uint8_t> bytes;size_t limit=SIZE_MAX;};
struct JSStructuredCloneReader {std::vector<uint8_t> bytes;size_t pos=0;};
static bool JS_WriteBytes(JSStructuredCloneWriter* w,const void* p,size_t n){if(n>w->limit-w->bytes.size())return false;auto b=static_cast<const uint8_t*>(p);w->bytes.insert(w->bytes.end(),b,b+n);return true;}
static bool JS_ReadBytes(JSStructuredCloneReader* r,void* p,size_t n){if(n>r->bytes.size()-r->pos)return false;std::memcpy(p,r->bytes.data()+r->pos,n);r->pos+=n;return true;}
static bool JS_WriteUint32Pair(JSStructuredCloneWriter* w,uint32_t a,uint32_t b){return JS_WriteBytes(w,&a,4)&&JS_WriteBytes(w,&b,4);}
static bool JS_ReadUint32Pair(JSStructuredCloneReader* r,uint32_t* a,uint32_t* b){return JS_ReadBytes(r,a,4)&&JS_ReadBytes(r,b,4);}
READ_SUFFIX
WRITE_SUFFIX
static bool ReadNullInfo(JSStructuredCloneReader* aReader,PrincipalInfo& aInfo){READ_BRANCH return true;}
static bool WriteNullInfo(JSStructuredCloneWriter* aWriter,const PrincipalInfo& aInfo){WRITE_BRANCH}
static bool roundTrip(const PrincipalInfo& input,PrincipalInfo& output,std::vector<uint8_t>* saved=nullptr){
 JSStructuredCloneWriter w;if(!WriteNullInfo(&w,input))return false;
 JSStructuredCloneReader r{w.bytes};uint32_t tag,unused;
 if(!JS_ReadUint32Pair(&r,&tag,&unused)||tag!=SCTAG_DOM_NULL_PRINCIPAL||!ReadNullInfo(&r,output))return false;
 if(saved)*saved=w.bytes;return true;
}
static void check(bool v,const char* text){if(!v){std::fprintf(stderr,"FAIL: %s\n",text);std::exit(1);}}
int main(){
 PrincipalOriginAttributes attrs;attrs.suffix="^userContextId=7&privateBrowsingId=1";
 PrincipalInfo input(attrs,"moz-nullprincipal:{original}"),output;
 std::vector<uint8_t> bytes;check(roundTrip(input,output,&bytes),"null-principal clone roundtrip");
 check(output.spec()==input.spec(),"preserve URI through actual read/write branches");
 check(output.attrs().suffix==attrs.suffix,"preserve origin attributes");
 for(size_t n=8;n<bytes.size();n++){
  JSStructuredCloneReader r{std::vector<uint8_t>(bytes.begin()+8,bytes.begin()+n)};
  check(!ReadNullInfo(&r,output),"propagate every truncated payload error");
 }
 for(size_t n=0;n<bytes.size();n++){
  JSStructuredCloneWriter w;w.limit=n;check(!WriteNullInfo(&w,input),"propagate writer failure");
 }
 // An old clone deliberately had an empty spec. It must still produce a
 // fresh opaque URI rather than forwarding an invalid empty URI to IPC.
 JSStructuredCloneWriter old;
 check(JS_WriteUint32Pair(&old,attrs.suffix.Length(),0)&&JS_WriteBytes(&old,attrs.suffix.get(),attrs.suffix.Length()),"legacy payload");
 JSStructuredCloneReader a{old.bytes},b{old.bytes};PrincipalInfo first,second;
 check(ReadNullInfo(&a,first)&&ReadNullInfo(&b,second),"accept old empty-spec clones");
 check(first.spec().find("moz-nullprincipal:")==0 && first.spec()!=second.spec(),"legacy clones receive fresh distinct URIs");
 check(first.attrs().suffix==attrs.suffix,"legacy clones retain attributes");
 std::puts("PASS: actual principal clone branches preserve URI/attributes, legacy clones, and stream errors");
}
'''.replace('READ_SUFFIX', function(source, 'ReadSuffixAndSpec')).replace(
        'WRITE_SUFFIX', function(source, 'WriteSuffixAndSpec')).replace(
        'READ_BRANCH', read).replace('WRITE_BRANCH', write)
    with tempfile.TemporaryDirectory(prefix='bluefox-principal-clone-') as directory:
        path = Path(directory) / 'probe.cpp'
        path.write_text(code)
        binary = Path(directory) / 'probe'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(path), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
