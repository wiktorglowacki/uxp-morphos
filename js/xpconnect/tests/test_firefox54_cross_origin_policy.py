#!/usr/bin/env python3
"""Exercise actual proxy-policy and cross-origin denial bodies with JS adapters.

Exception/string/context services are observable host adapters; the registered
opaque-frame test validates actual DOMException objects in a native browser.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def function(source, marker):
    start = source.index(marker)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def declaration(source, marker):
    start = source.index(marker)
    return source[start:source.index(';', start) + 1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    parser.add_argument('--operation-source', type=Path)
    args = parser.parse_args()
    def read(path):
        return (args.tree / path).read_text()
    access = read('js/xpconnect/wrappers/AccessCheck.cpp')
    policy = read('js/xpconnect/wrappers/AccessCheck.h')
    proxy = read('js/public/Proxy.h')
    filtering = read('js/xpconnect/wrappers/FilteringWrapper.cpp')
    operations = args.operation_source.read_text() if args.operation_source else filtering
    report = 'void ' + function(access, 'AccessCheck::reportCrossOriginDenial(') if 'AccessCheck::reportCrossOriginDenial(' in access else ''
    deny = function(policy[policy.index('struct CrossOriginAccessiblePropertiesOnly'):], '    static bool deny(')
    enter = 'template<class Base,class Policy> bool ' + function(filtering, 'FilteringWrapper<Base, Policy>::enter(')
    constructor = function(proxy, '    AutoEnterPolicy(JSContext* cx,')
    code = r'''
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>
struct JSObject{};struct Id{int kind=1;std::string value="document";};using jsid=Id;
struct JSContext{bool pending=false,allow=false,checkError=false,sourceFails=false,stringFails=false;std::string name,message;int code=0;};
namespace JS{
 template<class T>using Handle=T;using HandleObject=JSObject*;using HandleId=Id;
 struct PropertyDescriptor{};struct ObjectOpResult{};
 struct RootedValue{Id id;RootedValue(JSContext*,Id v):id(v){}};
 struct RootedString{const char* value;RootedString(JSContext*,const char* v):value(v){}operator const char*()const{return value;}};
}
using JS::HandleObject;using JS::HandleId;using JS::Handle;using JS::PropertyDescriptor;
namespace js {struct Wrapper{enum Action{NONE=0,GET=1,SET=2,CALL=4,ENUMERATE=8,GET_PROPERTY_DESCRIPTOR=16};};static Id IdToValue(Id id){return id;}}
struct String:std::string{using std::string::string;String(std::string v):std::string(v){}};
using nsAutoCString=String;using nsACString=String;
#define NS_LITERAL_CSTRING(s) String(s)
#define NS_ERROR_DOM_SECURITY_ERR 18
#define JSID_IS_VOID(id) ((id).kind==0)
static bool JS_IsExceptionPending(JSContext* cx){return cx->pending;}
static void generic(JSContext* cx,const char* message){cx->pending=true;cx->name="Error";cx->message=message;}
static void JS_ReportErrorASCII(JSContext* cx,const char* message){generic(cx,message);}
static const char* JS_ValueToSource(JSContext* cx,JS::RootedValue value){if(cx->sourceFails){generic(cx,"source failure");return nullptr;}static std::string text;text=value.id.kind==2?"Symbol(blocked)":"\""+value.id.value+"\"";return text.c_str();}
struct nsAutoJSString:std::string{bool init(JSContext* cx,JS::RootedString s){if(cx->stringFails){generic(cx,"string failure");return false;}assign(s.value);return true;}};
static String NS_ConvertUTF16toUTF8(const nsAutoJSString& s){return String(s);}
struct ErrorResult{int code=0;String message;void ThrowDOMException(int c,const String& s){code=c;message=s;}void MaybeSetPendingException(JSContext* cx){cx->pending=true;cx->name="SecurityError";cx->code=code;cx->message=message;}};
struct AccessCheck{static void reportCrossOriginDenial(JSContext*,JS::HandleId,const nsACString&);};
REPORT
struct CrossPolicy{
 static bool check(JSContext* cx,JSObject*,Id,js::Wrapper::Action){if(cx->checkError){generic(cx,"existing failure");return false;}return cx->allow;}
 DENY
};
class BaseProxyHandler{
public:
 using Action=js::Wrapper::Action;bool hasSecurityPolicy()const{return true;}
 BASE_DECL
};
using Wrapper=js::Wrapper;
BASE_BODY
template<class Base,class Policy>class FilteringWrapper:public Base{public:FILTER_DECL};
ENTER
struct AutoEnterPolicy{
 bool allow=false,rv=false;using Action=js::Wrapper::Action;
 void recordEnter(JSContext*,JSObject*,Id,Action){}
 void reportErrorIfExceptionIsNotPending(JSContext* cx,Id){if(!cx->pending)generic(cx,"generic policy denial");}
 CONSTRUCTOR
};
class CrossOriginXrayWrapper{public:
 bool defineProperty(JSContext*,JS::Handle<JSObject*>,JS::Handle<jsid>,JS::Handle<PropertyDescriptor>,JS::ObjectOpResult&)const;
 bool delete_(JSContext*,JS::Handle<JSObject*>,JS::Handle<jsid>,JS::ObjectOpResult&)const;
};
DEFINE
DELETE
static void check(bool v,const char* m){if(!v){std::fprintf(stderr,"FAIL: %s\n",m);std::exit(1);}}
int main(){
 FilteringWrapper<BaseProxyHandler,CrossPolicy> handler;JSObject object;Id id;
 for(auto action:{Wrapper::GET,Wrapper::SET,Wrapper::GET_PROPERTY_DESCRIPTOR}){
  JSContext cx;AutoEnterPolicy p(&cx,&handler,&object,id,action,true);
  check(!p.allow&&cx.pending&&cx.name=="SecurityError"&&cx.code==18,"denied access must be DOM SecurityError");
  JSContext silent;AutoEnterPolicy noThrow(&silent,&handler,&object,id,action,false);
  check(!noThrow.allow&&!silent.pending,"mayThrow=false must remain silent");
 }
 for(bool mayThrow:{false,true}){
  JSContext cx;AutoEnterPolicy p(&cx,&handler,&object,id,Wrapper::ENUMERATE,mayThrow);
  check(!p.allow&&p.rv&&!cx.pending,"enumeration denial remains silent");
 }
 JSContext allowed;allowed.allow=true;AutoEnterPolicy yes(&allowed,&handler,&object,id,Wrapper::GET,true);
 check(yes.allow&&!allowed.pending,"allowed access remains permitted");
 JSContext existing;existing.checkError=true;AutoEnterPolicy prior(&existing,&handler,&object,id,Wrapper::GET,true);
 check(!prior.allow&&existing.name=="Error"&&existing.message=="existing failure","preserve exception from policy check");
 CrossOriginXrayWrapper cross;JS::ObjectOpResult result;JS::PropertyDescriptor descriptor;
 JSContext define;check(!cross.defineProperty(&define,&object,id,descriptor,result)&&define.name=="SecurityError"&&define.code==18,"define denial must use DOM SecurityError");
 JSContext deleted;check(!cross.delete_(&deleted,&object,id,result)&&deleted.name=="SecurityError"&&deleted.code==18,"delete denial must use DOM SecurityError");
 HELPER_TESTS
 std::puts("PASS: actual proxy dispatch/policy denial preserves mayThrow, enumeration, prior exceptions and DOM SecurityError operations");
}
'''
    helper_tests = r'''
 JSContext pending;generic(&pending,"original");AccessCheck::reportCrossOriginDenial(&pending,id,NS_LITERAL_CSTRING("access"));check(pending.name=="Error"&&pending.message=="original","reporter preserves pending exception");
 JSContext voidId;AccessCheck::reportCrossOriginDenial(&voidId,Id{0,{}},NS_LITERAL_CSTRING("access"));check(voidId.name=="SecurityError"&&voidId.message=="Permission denied to access object","void ID reports generic DOM denial");
 JSContext symbol;AccessCheck::reportCrossOriginDenial(&symbol,Id{2,"blocked"},NS_LITERAL_CSTRING("delete"));check(symbol.name=="SecurityError"&&symbol.message.find("Symbol(blocked)")!=std::string::npos,"symbol denial formatting");
 for(bool sourceError:{false,true}){JSContext failure;failure.sourceFails=sourceError;failure.stringFails=!sourceError;AccessCheck::reportCrossOriginDenial(&failure,id,NS_LITERAL_CSTRING("access"));check(failure.name=="Error"&&failure.message==(sourceError?"source failure":"string failure"),"preserve formatting failure");}
'''
    code = code.replace('REPORT', report).replace('DENY', deny)
    code = code.replace('BASE_DECL', declaration(proxy, '    virtual bool enter('))
    code = code.replace('BASE_BODY', 'bool ' + function(read('js/src/proxy/BaseProxyHandler.cpp'), 'BaseProxyHandler::enter('))
    code = code.replace('FILTER_DECL', declaration(read('js/xpconnect/wrappers/FilteringWrapper.h'), '    virtual bool enter('))
    code = code.replace('ENTER', enter).replace('CONSTRUCTOR', constructor)
    code = code.replace('DEFINE', 'bool ' + function(operations, 'CrossOriginXrayWrapper::defineProperty('))
    code = code.replace('DELETE', 'bool ' + function(operations, 'CrossOriginXrayWrapper::delete_('))
    code = code.replace('HELPER_TESTS', helper_tests if report else '')
    with tempfile.TemporaryDirectory(prefix='bluefox-cross-origin-policy-') as directory:
        path = Path(directory) / 'probe.cpp'
        path.write_text(code)
        binary = Path(directory) / 'probe'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(path), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
