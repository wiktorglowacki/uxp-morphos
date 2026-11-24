#!/usr/bin/env python3
"""Exercise actual PropertyListUtils reader with bounded file/reader adapters."""
import argparse
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[3]


def body(source, signature):
    start = source.index('{', source.index(signature))
    cursor, depth = start + 1, 1
    while depth:
        depth += (source[cursor] == '{') - (source[cursor] == '}')
        cursor += 1
    return source[start + 1:cursor - 1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source-root', type=Path, default=ROOT)
    parser.add_argument('--omit-rejection-handler', action='store_true')
    args = parser.parse_args()
    method = body((args.source_root / 'toolkit/modules/PropertyListUtils.jsm').read_text(), 'read: function PLU_read')
    if args.omit_rejection_handler:
        method = method.replace('.catch(reportFailure)', '')
    program = r'''
const assert=require('assert');let checks=0,mode,errors;
function check(value,message){assert(value,message);checks++;}
class LocalFile{exists(){return mode!=='missing';}}
class File{static createFromNsIFile(){return mode==='reject'||mode==='missing'?Promise.reject(Error('file creation failed')):Promise.resolve(new File());}}
class FileReader{
 constructor(){if(mode==='constructor')throw Error('reader failed');this.DONE=2;this.readyState=2;this.result='bytes';}
 addEventListener(name,fn){this.listener=fn;}
 removeEventListener(name,fn){check(fn===this.listener,'remove actual loadend listener');}
 readAsArrayBuffer(file){check(file instanceof File,'reader receives File, never Promise');if(mode==='read')throw Error('read failed');queueMicrotask(()=>this.listener());}
}
const Ci={nsILocalFile:LocalFile,nsIThread:{DISPATCH_NORMAL:0}},Cu={reportError(error){errors.push(error);}};
const Services={tm:{mainThread:{dispatch(fn){queueMicrotask(fn);}}}};
'''
    program += 'const read=new Function("aFile","aCallback",' + json.dumps(method) + ');\n'
    program += r'''
(async function(){
 for(mode of ['success','missing','reject','constructor','read','domFile']){
  errors=[];let calls=[],returned=false;
  const reader={_readFromArrayBufferSync(bytes){check(bytes==='bytes','parser receives real reader output');return 'root';}};
  read.call(reader,mode==='domFile'?new File():new LocalFile(),value=>{check(returned,'callback is asynchronous');calls.push(value);});
  returned=true;await new Promise(resolve=>setTimeout(resolve,10));
  check(calls.length===1,'callback exactly once after success or failure');
  check(calls[0]===((mode==='success'||mode==='domFile')?'root':null),'callback result matches actual outcome');
 }
 let invalid=false;try{read.call({}, {},()=>{});}catch(error){invalid=true;}check(invalid,'invalid file rejected synchronously');
 invalid=false;try{read.call({},new File(),null);}catch(error){invalid=true;}check(invalid,'invalid callback rejected synchronously');
 console.log(JSON.stringify({pass:true,checks,scope:'actual PropertyListUtils method; bounded files, FileReader and task queue'}));
})().catch(error=>{console.error(error);process.exitCode=1;});
'''
    result = subprocess.run(['node', '--unhandled-rejections=warn', '-e', program], capture_output=True, text=True)
    print(result.stdout, end='')
    if result.returncode:
        print(result.stderr, end='')
    return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
