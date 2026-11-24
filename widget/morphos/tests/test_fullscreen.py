"""Compile the exact candidate method against explicit lifecycle/geometry stubs.

This is a control-flow check, not a Gecko DOM, native Intuition or video test.
"""
from pathlib import Path
import hashlib,json,re,subprocess,tempfile
H=Path(__file__).resolve().parent
s=(H.parent/'nsWindow.cpp').read_text()
method=re.search(r'nsresult\nnsWindow::MakeFullScreen\(.*?\n\{.*?\n\}',s,re.S).group()
stub=r'''
#include <cassert>
#include <cstdio>
#include <functional>
#include <vector>
using nsresult=int;
const int NS_OK=0,NS_ERROR_NOT_AVAILABLE=1,NS_ERROR_OUT_OF_MEMORY=2;
static void MorphOSTrace(const char*,...){}
struct UnusedT { template<class T> const UnusedT& operator<<(const T&) const { return *this; } } Unused;
enum nsSizeMode {nsSizeMode_Normal,nsSizeMode_Minimized,nsSizeMode_Maximized,nsSizeMode_Fullscreen};
struct nsIScreen{};
struct nsWindow;
int checks=0;
#define CHECK(x) do { ++checks;assert(x); } while(0)
struct Listener {
 nsWindow* owner=nullptr;std::vector<bool> states;std::function<void(bool)> hook;
 void FullscreenChanged(bool);
};
struct nsBaseWidget {
 nsSizeMode mSizeMode=nsSizeMode_Normal;
 void SetSizeMode(nsSizeMode m) {mSizeMode=m;}
 void InfallibleMakeFullScreen(bool,nsIScreen*);
};
struct nsWindow:nsBaseWidget {
 bool mIsDestroyed=false;void* mWindow=this;Listener* mWidgetListener=nullptr;
 nsSizeMode mSizeModeBeforeFullscreen=nsSizeMode_Normal;
 bool mHasFullscreenGeometry=false;
 int refs=0,maxRefs=0,geometryCalls=0,notifications=0;
 bool appliedFullscreen=false,destroyInGeometry=false,loseListenerInGeometry=false,failGeometry=false;
 bool callerFrozen=false,pendingRequestInstalled=false;
 int x=40,y=50,width=900,height=700,savedX=0,savedY=0,savedWidth=0,savedHeight=0,geometrySaves=0;
 std::function<void()> geometryHook;
 nsresult MakeFullScreen(bool,nsIScreen*=nullptr);
 bool ApplyFullscreenGeometry(bool);
};
template<class T>struct RefPtr {
 T* p; explicit RefPtr(T* a):p(a){++p->refs;if(p->refs>p->maxRefs)p->maxRefs=p->refs;}
 ~RefPtr(){--p->refs;}
};
bool nsWindow::ApplyFullscreenGeometry(bool fs) {
 auto*w=this;CHECK(w->refs>0);++w->geometryCalls;
 CHECK(w->mHasFullscreenGeometry==fs);
 // No back buffer for the new geometry: nothing is torn down.
 if(w->failGeometry)return false;
 if(fs){w->savedX=w->x;w->savedY=w->y;w->savedWidth=w->width;w->savedHeight=w->height;++w->geometrySaves;w->x=w->y=0;w->width=2048;w->height=1152;}
 else{w->x=w->savedX;w->y=w->savedY;w->width=w->savedWidth;w->height=w->savedHeight;}
 w->appliedFullscreen=fs;
 if(w->geometryHook)w->geometryHook();
 if(w->destroyInGeometry)w->mIsDestroyed=true;
 if(w->loseListenerInGeometry)w->mWidgetListener=nullptr;
 return true;
}
void Listener::FullscreenChanged(bool fs) {
 CHECK(owner->callerFrozen);CHECK(owner->pendingRequestInstalled);
 // A separate ordinary Minimized state may coexist while geometry stays fullscreen.
 CHECK(owner->mHasFullscreenGeometry==fs);
 CHECK(owner->appliedFullscreen==fs);CHECK(!owner->mIsDestroyed);
 ++owner->notifications;states.push_back(fs);owner->callerFrozen=false;
 if(hook)hook(fs);
}
static nsresult request(nsWindow&w,bool fs) {
 w.pendingRequestInstalled=true;w.callerFrozen=true;
 nsresult rv=w.MakeFullScreen(fs);
 // Models the existing caller fallback after a failing MakeFullScreen.
 if(rv!=NS_OK)w.callerFrozen=false;
 CHECK(!w.callerFrozen);CHECK(w.refs==0);return rv;
}
static void connect(nsWindow&w,Listener&l){w.mWidgetListener=&l;l.owner=&w;}
'''.replace('nsIScreen*=nullptr','nsIScreen* = nullptr')
tests=r'''
int main(){
 {nsWindow w;Listener l;connect(w,l);
  CHECK(request(w,true)==NS_OK);CHECK(w.geometryCalls==1&&w.notifications==1);
  CHECK(request(w,true)==NS_OK);CHECK(w.geometryCalls==1&&w.notifications==2);
  CHECK(request(w,false)==NS_OK);CHECK(w.geometryCalls==2&&w.notifications==3);
  CHECK(request(w,false)==NS_OK);CHECK(w.geometryCalls==2&&w.notifications==4);
  CHECK((l.states==std::vector<bool>{true,true,false,false}));
 }
 {nsWindow w;Listener l;connect(w,l);w.mSizeMode=nsSizeMode_Maximized;
  CHECK(request(w,true)==NS_OK);CHECK(w.mSizeModeBeforeFullscreen==nsSizeMode_Maximized);
  CHECK(request(w,false)==NS_OK);CHECK(w.mSizeMode==nsSizeMode_Maximized);
 }
 {nsWindow w;Listener l;connect(w,l);w.mWindow=nullptr;
  CHECK(request(w,true)==NS_ERROR_NOT_AVAILABLE);CHECK(w.geometryCalls==0&&w.notifications==0);}
 {nsWindow w;Listener l;connect(w,l);w.mIsDestroyed=true;
  CHECK(request(w,true)==NS_ERROR_NOT_AVAILABLE);CHECK(w.geometryCalls==0&&w.notifications==0);}
 {nsWindow w;CHECK(request(w,true)==NS_ERROR_NOT_AVAILABLE);CHECK(w.geometryCalls==0&&w.notifications==0);}
 {nsWindow w;Listener l;connect(w,l);w.destroyInGeometry=true;
  CHECK(request(w,true)==NS_ERROR_NOT_AVAILABLE);CHECK(w.geometryCalls==1&&w.notifications==0);}
 {nsWindow w;Listener l;connect(w,l);w.loseListenerInGeometry=true;
  CHECK(request(w,true)==NS_ERROR_NOT_AVAILABLE);CHECK(w.geometryCalls==1&&w.notifications==0);}
 {nsWindow w;Listener l;connect(w,l);l.hook=[&](bool){w.mIsDestroyed=true;};
  CHECK(request(w,true)==NS_OK);CHECK(w.notifications==1&&w.mIsDestroyed&&w.refs==0);}
 {nsWindow w;Listener l;connect(w,l);bool nested=false;
  l.hook=[&](bool fs){if(fs&&!nested){nested=true;w.pendingRequestInstalled=true;w.callerFrozen=true;CHECK(w.MakeFullScreen(false)==NS_OK);}};
  CHECK(request(w,true)==NS_OK);CHECK(w.mSizeMode==nsSizeMode_Normal);
  CHECK((l.states==std::vector<bool>{true,false}));CHECK(w.geometryCalls==2&&w.notifications==2&&w.maxRefs==2);
 }

 // Actual P2: inherited ordinary SetSizeMode only mutates mSizeMode, not native fullscreen geometry.
 for(nsSizeMode initial:{nsSizeMode_Normal,nsSizeMode_Maximized}){
  nsWindow w;Listener l;connect(w,l);w.mSizeMode=initial;
  CHECK(request(w,true)==NS_OK);CHECK(w.mHasFullscreenGeometry&&w.geometrySaves==1);
  w.SetSizeMode(nsSizeMode_Minimized);CHECK(w.mSizeMode==nsSizeMode_Minimized&&w.appliedFullscreen);
  CHECK(request(w,false)==NS_OK);
  CHECK(!w.mHasFullscreenGeometry&&!w.appliedFullscreen&&w.mSizeMode==initial);
  CHECK(w.x==40&&w.y==50&&w.width==900&&w.height==700&&w.geometryCalls==2&&w.geometrySaves==1);
 }
 {nsWindow w;Listener l;connect(w,l);w.mSizeMode=nsSizeMode_Maximized;
  CHECK(request(w,true)==NS_OK);w.SetSizeMode(nsSizeMode_Minimized);
  CHECK(request(w,true)==NS_OK);CHECK(w.geometryCalls==1&&w.geometrySaves==1&&w.mSizeModeBeforeFullscreen==nsSizeMode_Maximized);
  CHECK(request(w,false)==NS_OK);CHECK(w.mSizeMode==nsSizeMode_Maximized&&w.x==40&&w.y==50&&w.width==900&&w.height==700);
 }
 // Duplicate entry while the geometry callback reenters must see the already installed bool and avoid saving fullscreen bounds.
 {nsWindow w;Listener l;connect(w,l);bool once=false;
  w.geometryHook=[&](){if(!once){once=true;w.pendingRequestInstalled=true;w.callerFrozen=true;CHECK(w.MakeFullScreen(true)==NS_OK);w.callerFrozen=true;}};
  CHECK(request(w,true)==NS_OK);CHECK(w.geometrySaves==1&&w.geometryCalls==1);
  w.geometryHook=nullptr;CHECK(request(w,false)==NS_OK);CHECK(w.x==40&&w.y==50&&w.width==900&&w.height==700&&w.geometrySaves==1);
 }
 // A geometry without a back buffer reverts the widget state and reports the
 // error without completing, so the next toggle is not compared away.
 for(nsSizeMode initial:{nsSizeMode_Normal,nsSizeMode_Maximized}){
  nsWindow w;Listener l;connect(w,l);w.mSizeMode=initial;w.failGeometry=true;
  CHECK(request(w,true)==NS_ERROR_OUT_OF_MEMORY);
  CHECK(!w.mHasFullscreenGeometry&&w.mSizeMode==initial&&w.notifications==0&&w.geometryCalls==1);
  w.failGeometry=false;CHECK(request(w,true)==NS_OK);
  CHECK(w.mHasFullscreenGeometry&&w.notifications==1&&w.geometryCalls==2);
  w.failGeometry=true;CHECK(request(w,false)==NS_ERROR_OUT_OF_MEMORY);
  CHECK(w.mHasFullscreenGeometry&&w.mSizeMode==nsSizeMode_Fullscreen&&w.notifications==1);
 }
 std::printf("exact-method lifecycle assertions=%d PASS\n",checks);
}
'''
temporary=tempfile.TemporaryDirectory(prefix='morphos-fullscreen-')
folder=Path(temporary.name)
variants={'candidate':method,'missing-completion':method.replace('  mWidgetListener->FullscreenChanged(aFullScreen);','  /* mutant: missing callback */'),
          'missing-strong-reference':method.replace('  RefPtr<nsWindow> kungFuDeathGrip(this);','  /* mutant: missing lifetime protection */'),
          'old-mutable-size-mode':method.replace('aFullScreen != mHasFullscreenGeometry','aFullScreen != (mSizeMode == nsSizeMode_Fullscreen)'),
          'late-geometry-state':method.replace('    mHasFullscreenGeometry = aFullScreen;\n','').replace('    if (!ApplyFullscreenGeometry(aFullScreen)) {','    bool applied = ApplyFullscreenGeometry(aFullScreen);\n    mHasFullscreenGeometry = aFullScreen;\n    if (!applied) {'),
          'early-completion':method.replace('    if (!ApplyFullscreenGeometry(aFullScreen)) {','    mWidgetListener->FullscreenChanged(aFullScreen);\n    if (!ApplyFullscreenGeometry(aFullScreen)) {'),
          'no-revert-on-failure':method.replace('      mHasFullscreenGeometry = !aFullScreen;\n','')}
# A mutant that no longer applies would silently equal the candidate.
assert all(body!=method for name,body in variants.items() if name!='candidate')
results={}
for name,body in variants.items():
    cpp=folder/(name+'.cpp');binary=folder/name;cpp.write_text(stub+'\n'+body+'\n'+tests)
    build=subprocess.run(['c++','-std=c++11','-Wall','-Wextra','-Werror',str(cpp),'-o',str(binary)],capture_output=True,text=True)
    assert build.returncode==0,build.stderr
    run=subprocess.run([str(binary)],capture_output=True,text=True)
    assert (run.returncode==0)==(name=='candidate'),(name,run.returncode)
    results[name]=dict(native=False,compileRC=build.returncode,runRC=run.returncode,stdout=run.stdout,stderr=run.stderr,cppSHA256=hashlib.sha256(cpp.read_bytes()).hexdigest())
print(json.dumps(results,indent=2))
temporary.cleanup()
