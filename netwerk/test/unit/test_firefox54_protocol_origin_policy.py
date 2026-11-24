#!/usr/bin/env python3
"""Exercise actual protocol helper and full-spec policy blocks with adapters.

The generated XPIDL header, complete principal/netutil TUs and real native
principal regression are qualified separately; this check is not native IPC.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def method(source, signature):
    start = source.index(signature)
    cursor = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[cursor] == '{') - (source[cursor] == '}')
        cursor += 1
    return source[start:cursor]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source-root', type=Path, default=ROOT)
    parser.add_argument('--omit-error-guard', action='store_true')
    parser.add_argument('--generated-header', type=Path)
    args = parser.parse_args()
    source = (args.source_root / 'netwerk/base/nsIProtocolHandler.idl').read_text()
    enabled = re.search(r'#if defined\(MOZ_THUNDERBIRD\).*?#endif', source, re.S)
    if enabled:
        policy = enabled.group()
    else:
        policy = '#define IS_ORIGIN_IS_FULL_SPEC_DEFINED 1'
    getter = method(source, 'nsresult DoGetProtocolFlags(')
    if args.generated_header:
        generated = args.generated_header.read_text()
        assert getter == method(generated, 'nsresult DoGetProtocolFlags(')
        assert enabled.group() in generated if enabled else policy in generated
        getter = method(generated, 'nsresult DoGetProtocolFlags(')
    io = method((args.source_root / 'netwerk/base/nsIOService.cpp').read_text(), 'nsIOService::GetProtocolFlags(')
    io = 'nsresult ' + io
    if args.omit_error_guard:
        io = io.replace('if (NS_SUCCEEDED(rv)) {', 'if (true) {')
    netutil = (args.source_root / 'netwerk/base/nsNetUtil.cpp').read_text()
    blocks = re.findall(r'#if IS_ORIGIN_IS_FULL_SPEC_DEFINED\n(.*?)#endif', netutil, re.S)
    guarded = len(blocks) == 2
    # Old source blocks are unguarded; capture their original exact text.
    if not guarded:
        for signature in ['uint32_t\nNS_SecurityHashURI(', 'bool\nNS_SecurityCompareURIs(']:
            function = method(netutil, signature)
            begin = function.index('    bool hasFlag;')
            end = function.index('\n    // Compare hosts', begin) if 'CompareURIs' in signature else function.index('\n    nsAutoCString host;', begin)
            blocks.append(function[begin:end])
    principal = (ROOT / 'caps/nsPrincipal.cpp').read_text()
    principal_block = re.search(r'#if IS_ORIGIN_IS_FULL_SPEC_DEFINED\n(.*?)#endif', principal, re.S).group(1)
    common = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
using nsresult=int;constexpr int NS_OK=0,NS_ERROR_FAILURE=-1;
static bool NS_FAILED(int r){return r<0;}static bool NS_SUCCEEDED(int r){return !NS_FAILED(r);}
#define NS_ENSURE_SUCCESS(v,r) do{if(NS_FAILED(v))return r;}while(0)
#define MOZ_RELEASE_ASSERT(v,...) do{if(!(v))std::exit(77);}while(0)
static unsigned checks=0,queries=0;static void check(bool v,const char*m){checks++;if(!v){std::fprintf(stderr,"FAIL %s\n",m);std::exit(1);}}
struct nsIURI{unsigned flags=0;int status=0;std::string spec="https://site.test/path";int GetAsciiSpec(std::string& s){s=spec;return 0;}int GetSpec(std::string& s){s=spec;return 0;}};
struct nsAutoCString:std::string{bool Equals(const nsAutoCString& s)const{return *this==s;}};
namespace mozilla{static unsigned HashString(const nsAutoCString& s){return s.size();}}
template<class T>using nsCOMPtr=T*;template<class T>T** getter_AddRefs(T*& p){p=nullptr;return &p;}
struct nsIProtocolHandler;struct nsIProtocolHandlerWithDynamicFlags{unsigned flags=0;int status=0;int GetFlagsForURI(nsIURI*,unsigned* out){*out=flags;return status;}};
static nsIProtocolHandlerWithDynamicFlags* do_QueryInterface(nsIProtocolHandler*);
struct nsIProtocolHandler{static constexpr unsigned ORIGIN_IS_FULL_SPEC=1<<20;unsigned flags=0;int status=0;nsIProtocolHandlerWithDynamicFlags* dynamic=nullptr;int GetProtocolFlags(unsigned* out){*out=flags;return status;}GETTER};
static nsIProtocolHandlerWithDynamicFlags* do_QueryInterface(nsIProtocolHandler* p){return p->dynamic;}
struct nsIOService{nsIProtocolHandler* handler;int GetProtocolHandler(const char*,nsIProtocolHandler** out){*out=handler;return handler?0:-1;}nsresult GetProtocolFlags(const char*,unsigned*);};
static int NS_URIChainHasFlags(nsIURI* uri,unsigned,bool* full){queries++;*full=uri->flags&nsIProtocolHandler::ORIGIN_IS_FULL_SPEC;return uri->status;}
'''.replace('GETTER', getter)
    principal_function = 'static int principal(nsIURI* origin,std::string& aOrigin){nsresult rv;\n#if IS_ORIGIN_IS_FULL_SPEC_DEFINED\n' + principal_block + '\n#endif\nreturn 0;}\n'
    hash_block, compare_block = blocks
    if guarded:
        hash_block = '#if IS_ORIGIN_IS_FULL_SPEC_DEFINED\n' + hash_block + '\n#endif\n'
        compare_block = '#if IS_ORIGIN_IS_FULL_SPEC_DEFINED\n' + compare_block + '\n#endif\n'
    functions = principal_function + 'static unsigned hash(nsIURI* baseURI){\n' + hash_block + '\nreturn 1234;}\n' + 'static bool compare(nsIURI* sourceBaseURI,nsIURI* targetBaseURI){\n' + compare_block + '\nreturn true;}\n'
    tail = r'''
int main(int argc,char**argv){
 nsIProtocolHandler handler;nsIProtocolHandlerWithDynamicFlags dynamic;nsIOService io{&handler};nsIURI uri;
 if(argc>1){unsigned f=1<<20;handler.flags=f;if(std::string(argv[1])=="error"){handler.status=-1;check(io.GetProtocolFlags("https",&f)==-1,"failed getter status propagates without inspecting poisoned output");}else if(std::string(argv[1])=="invalid"){io.GetProtocolFlags("https",&f);}return 0;}
 for(bool dyn:{false,true})for(unsigned f:{0u,4u})for(int status:{0,-1}){handler.dynamic=dyn?&dynamic:nullptr;handler.flags=dynamic.flags=f;handler.status=dynamic.status=status;unsigned out=0;check(handler.DoGetProtocolFlags(&uri,&out)==status&&out==f,"dynamic/static flags and errors preserved");}
 queries=0;std::string origin;principal(&uri,origin);hash(&uri);compare(&uri,&uri);
#if IS_ORIGIN_IS_FULL_SPEC_DEFINED
 check(queries==3,"mail retains all three full-spec policy checks");
#else
 check(queries==0,"browser origin/hash/compare avoid full-spec flag queries");
#endif
 std::printf("PASS %u actual policy checks\n",checks);
}
'''
    with tempfile.TemporaryDirectory(prefix='bluefox54-origin-policy-') as directory:
        path = Path(directory) / 'probe.cpp'
        binary = Path(directory) / 'probe'
        path.write_text(policy + '\n' + common + io + '\n' + functions + tail)
        for name, defs, full in [('browser', [], False), ('thunderbird', ['-DMOZ_THUNDERBIRD=1'], True), ('suite', ['-DMOZ_SUITE=1'], True), ('mailnews', ['-DMOZ_MAILNEWS=1'], True)]:
            subprocess.run(['c++', '-std=c++17', *defs, str(path), '-o', str(binary)], check=True)
            for mode, expected in [([], 0), (['error'], 0), (['invalid'], 0 if full else 77)]:
                result = subprocess.run([str(binary), *mode], capture_output=True, text=True)
                print(name, mode, result.returncode, result.stdout.strip(), result.stderr.strip())
                if result.returncode != expected:
                    return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
