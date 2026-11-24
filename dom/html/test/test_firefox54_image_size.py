#!/usr/bin/env python3
"""Check the actual image-document size callback does not reset repeated frames.

Image and script-runner adapters expose queued resize/title side effects. Native
multipart-image display/zoom qualification remains a separate browser check.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    args = parser.parse_args()
    source = (args.source or ROOT / 'dom/html/ImageDocument.cpp').read_text()
    start = source.index('ImageDocument::OnSizeAvailable(')
    end = source.index('\n}', start) + 2
    method = source[start:end]
    code = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <vector>
using nsresult=int;constexpr int NS_OK=0;
struct imgIRequest {};
struct imgIContainer {int32_t w,h;void GetWidth(int32_t* v){*v=w;}void GetHeight(int32_t* v){*v=h;}};
struct nsIRunnable {std::function<void()> f;};
template<class T>using nsCOMPtr=std::shared_ptr<T>;
template<class T>nsCOMPtr<nsIRunnable> NewRunnableMethod(T* target,void(T::*method)()){
 return std::make_shared<nsIRunnable>(nsIRunnable{[target,method](){(target->*method)();}});
}
struct nsContentUtils {
 static std::vector<nsCOMPtr<nsIRunnable>> queued;
 static void AddScriptRunner(nsCOMPtr<nsIRunnable> r){queued.push_back(r);}
 static void Run(){auto q=queued;queued.clear();for(auto r:q)r->f();}
};
std::vector<nsCOMPtr<nsIRunnable>> nsContentUtils::queued;
struct ImageDocument {
 int32_t mImageWidth=0,mImageHeight=0;int resizes=0,titles=0;double zoom=1;
 void DefaultCheckOverflowing(){resizes++;zoom=0.5;}
 void UpdateTitleAndCharset(){titles++;}
 nsresult OnSizeAvailable(imgIRequest*,imgIContainer*);
};
nsresult METHOD
static void check(bool v,const char* text){if(!v){std::fprintf(stderr,"FAIL: %s\n",text);std::exit(1);}}
int main(){
 ImageDocument document;imgIContainer image{640,480};
 check(document.OnSizeAvailable(nullptr,&image)==NS_OK,"first dimensions succeed");
 check(document.titles==1&&nsContentUtils::queued.size()==1,"initial dimensions queue one resize/title update");
 nsContentUtils::Run();document.zoom=2;
 for(int i=0;i<5;i++)check(document.OnSizeAvailable(nullptr,&image)==NS_OK,"repeated multipart notification succeeds");
 check(document.titles==1&&nsContentUtils::queued.empty(),"unchanged multipart dimensions do not schedule resize/title updates");
 nsContentUtils::Run();check(document.resizes==1&&document.zoom==2,"repeated same-size frames preserve user zoom");
 unsigned cases=0;
 for(int oldW:{0,1,640})for(int oldH:{0,1,480})for(int newW:{0,1,640})for(int newH:{0,1,480}){
  ImageDocument d;d.mImageWidth=oldW;d.mImageHeight=oldH;d.zoom=2;imgIContainer next{newW,newH};
  bool changed=oldW!=newW||oldH!=newH;
  check(d.OnSizeAvailable(nullptr,&next)==NS_OK,"dimension transition succeeds");
  check(d.mImageWidth==newW&&d.mImageHeight==newH,"intrinsic dimensions retained");
  check(d.titles==int(changed)&&nsContentUtils::queued.size()==unsigned(changed),"only dimension changes schedule work");
  nsContentUtils::Run();check(d.resizes==int(changed),"queued resize executes once");cases++;
 }
 std::printf("PASS: actual callback preserves multipart zoom and handles %u dimension transitions\n",cases);
}
'''.replace('METHOD', method)
    with tempfile.TemporaryDirectory(prefix='bluefox-image-size-') as directory:
        path = Path(directory) / 'probe.cpp'
        path.write_text(code)
        binary = Path(directory) / 'probe'
        subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', str(path), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
