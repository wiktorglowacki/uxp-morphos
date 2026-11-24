#!/usr/bin/env python3
"""Run actual search/new-tab method bodies with bounded service adapters.

This checks principal propagation, not native DNS, sockets or XPConnect.
Pass --app-root to include the application callers alongside the engine service.
"""
import argparse
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[3]


def body(source, signature):
    start = source.index(signature)
    start = source.index('{', start)
    end, depth = start + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start + 1:end - 1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source-root', type=Path, default=ROOT)
    parser.add_argument('--app-root', type=Path)
    args = parser.parse_args()
    services = [('toolkit', args.source_root / 'toolkit/components/search/nsSearchService.js')]
    if args.app_root:
        services.append(('app', args.app_root / 'basilisk/components/search/service/nsSearchService.js'))
    program = r'''
const assert = require('assert');
let calls=[], attrs, failPrincipal=false, callbacks={callback:true};
const Components={interfaces:{nsISpeculativeConnect:1,nsIInterfaceRequestor:2,nsIWebNavigation:3,nsILoadContext:4}};
const Ci=Components.interfaces, Cr={NS_ERROR_INVALID_ARG:17}, Cu={reportError(){}};
const connector={speculativeConnect(uri,cb){calls.push({uri,principal:null,cb});},speculativeConnect2(uri,principal,cb){calls.push({uri,principal,cb});}};
const Services={io:{QueryInterface(){return connector;},newURI(url){return {spec:url,schemeIs(s){return url.startsWith(s+':');}};}},
 scriptSecurityManager:{createCodebasePrincipal(uri,attrs){if(failPrincipal)throw Error('principal failed');return {uri,attrs};}}};
const URLTYPE_SUGGEST_JSON='suggest';
const docShell={getOriginAttributes(){return attrs;}};
const window={document:{docShell},QueryInterface(){return {getInterface(){return {QueryInterface(){return callbacks;}};}};}};
let checks=0;
function check(value,message){assert(value,message);checks++;}
'''
    for name, path in services:
        source = path.read_text()
        program += 'const service' + name + '=new Function("options",' + json.dumps(body(source, '  speculativeConnect: function')) + ');\n'
        program += r'''
{
for(let privateBrowsingId of [0,1])for(let userContextId of [0,7])for(let firstPartyDomain of ['', 'example.org']){
 const given={privateBrowsingId,userContextId,firstPartyDomain};attrs={...given,appId:42};
 for(let explicit of [false,true])for(let differentSuggest of [false,true]){
  calls=[];const search={prePath:'https://search.test'},suggest={prePath:differentSuggest?'https://suggest.test':search.prePath};
  const engine={getSubmission(q,type){return {uri:type? suggest:search};},supportsResponseType(){return true;}};
  SERVICE.call(engine,{window,...(explicit?{originAttributes:given}:{})});
  check(calls.length===(differentSuggest?2:1),'only connect to a distinct suggestion origin');
  for(const call of calls){check(call.principal && call.principal.attrs===(explicit?given:attrs),'preserve caller attributes');check(call.principal.uri===search && call.cb===callbacks,'search principal and load context');}
 }
}
for(const invalid of [null,{}, {originAttributes:{}}]){let error;try{SERVICE.call({},invalid);}catch(e){error=e;}check(error===Cr.NS_ERROR_INVALID_ARG,'invalid options fail');}
calls=[];failPrincipal=true;let rejected=false;try{SERVICE.call({getSubmission(){return {uri:{}};}},{window});}catch(e){rejected=true;}failPrincipal=false;
check(rejected && calls.length===0,'principal failure never falls back to a privileged connection');
}
'''.replace('SERVICE', 'service' + name)
    if args.app_root:
        source = (args.app_root / 'basilisk/base/content/newtab/sites.js').read_text()
        program += 'const document={docShell}; const site=new Function(' + json.dumps(body(source, '  _speculativeConnect: function')) + ');\n'
        program += r'''
for(const url of ['http://example.test','https://example.test','about:home','file:///tmp/x','ftp://example.test']){
 calls=[];site.call({url});check(calls.length===(url.startsWith('http')?1:0),'new-tab only warms HTTP(S)');
 if(calls.length)check(calls[0].principal.attrs===attrs,'new-tab principal keeps docshell attributes');
}
failPrincipal=true;calls=[];site.call({url:'https://example.test'});failPrincipal=false;check(calls.length===0,'new-tab principal exception does not connect');
'''
        source = (args.app_root / 'basilisk/modules/ContentSearch.jsm').read_text()
        program += 'const contentSearch=new Function("msg","engineName",' + json.dumps(body(source, '  _onMessageSpeculativeConnect: function')) + ');\n'
        program += r'''
let delivered;Services.search={getEngineByName(){return {speculativeConnect(options){delivered=options;}};}};
let target={contentWindow:window,contentPrincipal:{originAttributes:attrs}};
contentSearch({target},'engine');check(delivered.window===window&&delivered.originAttributes===attrs,'content-search forwards the target principal context');
'''
        source = (args.app_root / 'basilisk/components/search/content/search.xml').read_text()
        start = source.index('<handler event="focus">')
        call = source[source.index('this.currentEngine.speculativeConnect(', start):]
        call = call[:call.index(');') + 2]
        program += 'new Function("window","gBrowser",' + json.dumps(call) + ').call({currentEngine:{speculativeConnect(o){delivered=o;}}},window,{contentPrincipal:{originAttributes:attrs}});check(delivered.originAttributes===attrs,"search-bar forwards selected content principal");\n'
    program += 'console.log(JSON.stringify({pass:true,checks,scope:"actual method bodies; bounded services, no native sockets"}));\n'
    result = subprocess.run(['node', '-e', program], capture_output=True, text=True)
    print(result.stdout, end='')
    if result.returncode:
        print(result.stderr, end='')
    return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
