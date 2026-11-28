#!/usr/bin/env python3
"""Compile actual popup mode/clear code; native compositing is a separate gate."""
from pathlib import Path
import subprocess,tempfile
p=Path(__file__).resolve().parents[3]
window=(p/'widget/morphos/nsWindow.cpp').read_text()
def body(s,signature):
 a=s.index(signature);b=s.index('\n}',a)+2;return s[a:b]
mode='\n'.join(body(window,x) for x in ['void\nnsWindow::SetTransparencyMode(', 'nsTransparencyMode\nnsWindow::GetTransparencyMode()', 'bool\nnsWindow::ReallocateSurface('])
a=window.index('  if (mIsTransparent) {',window.index('void\nnsWindow::Paint('));b=window.index('  gfxUtils::ClipToRegion',a);clear=window[a:b]
blit=body(window,'void\nnsWindow::BlitRegionLocked(')
assert blit.index('CopyStraightAlphaRect') < blit.index('mAlphaSurface.UploadRect') < blit.index('BltBitMapRastPort(bitmap')
assert 'uploaded = mAlphaSurface.UploadRect(rect.ToUnknownRect());' in blit
# A failed upload skips the rectangle before the blit picks the bitmap.
alphaUpload = blit.index('uploaded = mAlphaSurface.UploadRect(rect.ToUnknownRect());')
assert 'continue;' in blit[blit.index('if (!uploaded) {', alphaUpload):blit.index('(mIsTransparent ? mAlphaSurface : mSurface).BitMap();')]
assert window.count('WA_HasAlpha, FALSE') == window.count('OpenWindowTags(') >= 1
assert 'mAlphaSurface.Free();\n  mIsTransparent = false;' in body(window,'void\nnsWindow::Destroy()')
assert 'if (isPopup && aInitData && aInitData->mSupportTranslucency)' in window
state=r'''
#include <cstdio>
#include <cassert>
#include <cstdint>
#include <vector>
#include <utility>
#define FALSE 0
#define TRUE 1
#define TAG_DONE 0
#define WA_HasAlpha 1
#define SA_SourceAlphaSupport 2
#define SASA_SourceAlphaSupport_None 0
#define NS_WARNING(x) ((void)0)
using ULONG=unsigned long;
enum nsTransparencyMode{eTransparencyOpaque,eTransparencyTransparent,eTransparencyGlass};
enum {eWindowType_child,eWindowType_popup,eWindowType_toplevel,eWindowType_dialog};
struct Library{};static Library library;static bool haveLibrary=true,queryOK=true,setOK=true;static ULONG support=2;static int opens=0,closes=0,sets=0;
Library* OpenLibrary(const char*,int version){assert(version==51);++opens;return haveLibrary?&library:nullptr;}
void CloseLibrary(Library*){++closes;}
struct Window{ULONG alpha=0;};
ULONG GetAttr(int tag,void*obj,ULONG*out){if(!queryOK)return 0;*out=tag==SA_SourceAlphaSupport?support:static_cast<Window*>(obj)->alpha;return 1;}
void SetAttrs(Window*w,int tag,int v,int end){assert(tag==WA_HasAlpha&&end==0);++sets;if(setOK)w->alpha=v;}
struct LayoutDeviceIntRect{int x,y,width,height;LayoutDeviceIntRect(int a,int b,int c,int d):x(a),y(b),width(c),height(d){}};
#define MEMF_LARGEST 0
static void MorphOSTrace(const char*,...){}static unsigned long AvailMem(int){return 0;}
// Resize builds the new buffer in a local surface and swaps it in.
struct Surface{bool valid=true,fail=false;int w=4,h=4,allocs=0,frees=0;bool IsValid(){return valid;}int Width(){return w;}int Height(){return h;}bool Allocate(void*,int x,int y,const void* =nullptr,bool =true){++allocs;w=x;h=y;valid=!fail;return valid;}void TrimGpuCache(){}void Free(){++frees;valid=false;}void Swap(Surface&o){std::swap(valid,o.valid);std::swap(w,o.w);std::swap(h,o.h);}};
using WindowSurfaceMorphOS=Surface;
struct Manager{int destroyed=0;void Destroy(){++destroyed;}};
struct nsWindow{bool mIsDestroyed=false,mIsTransparent=false,mNativeSnapshotCurrent=false;uint64_t mNativeSnapshotGeneration=0;void InvalidateNativeSnapshot(){mNativeSnapshotCurrent=false;++mNativeSnapshotGeneration;}Window*mWindow=nullptr;int mWindowType=eWindowType_popup;nsWindow*mParent=nullptr;void*mScreen=reinterpret_cast<void*>(1);Surface mSurface,mAlphaSurface;Manager*mLayerManager=nullptr;LayoutDeviceIntRect mBounds{0,0,4,4};int invalidations=0;
 void Invalidate(LayoutDeviceIntRect r){assert(r.width==mBounds.width&&r.height==mBounds.height);++invalidations;}
 int overlayDetaches=0;void OverlayDetach(bool=false){++overlayDetaches;}const void* GpuOwner()const{return mWindowType==eWindowType_toplevel?this:nullptr;}bool AllowVramSurface()const{return mWindowType!=eWindowType_popup;}
 void SetTransparencyMode(nsTransparencyMode);nsTransparencyMode GetTransparencyMode();bool ReallocateSurface(WindowSurfaceMorphOS* aPrepared=nullptr);};
'''
statecases=r'''
int main(){Window native;Manager manager;nsWindow a;a.mWindow=&native;a.mAlphaSurface.valid=false;
 a.mWindowType=eWindowType_toplevel;a.SetTransparencyMode(eTransparencyTransparent);assert(sets==0&&opens==0&&!a.mAlphaSurface.valid&&a.GetTransparencyMode()==eTransparencyOpaque);
 a.mWindowType=eWindowType_dialog;a.SetTransparencyMode(eTransparencyTransparent);assert(sets==0);
 a.mWindowType=eWindowType_popup;haveLibrary=false;a.SetTransparencyMode(eTransparencyTransparent);assert(!a.mIsTransparent&&!native.alpha);haveLibrary=true;
 support=0;a.SetTransparencyMode(eTransparencyTransparent);assert(!a.mIsTransparent&&!native.alpha);support=2;
 queryOK=false;a.SetTransparencyMode(eTransparencyTransparent);assert(!a.mIsTransparent&&!native.alpha);queryOK=true;
 a.mAlphaSurface.fail=true;a.SetTransparencyMode(eTransparencyTransparent);assert(!a.mIsTransparent&&!native.alpha);a.mAlphaSurface.fail=false;
 setOK=false;a.SetTransparencyMode(eTransparencyTransparent);assert(!a.mIsTransparent&&!native.alpha&&!a.mAlphaSurface.valid);setOK=true;
 a.mLayerManager=&manager;a.SetTransparencyMode(eTransparencyTransparent);assert(a.mIsTransparent&&native.alpha==1&&a.GetTransparencyMode()==eTransparencyTransparent&&a.mAlphaSurface.valid);assert(manager.destroyed==1&&!a.mLayerManager&&a.invalidations==1);
 int calls=sets,alloc=a.mAlphaSurface.allocs;a.SetTransparencyMode(eTransparencyTransparent);assert(sets==calls&&a.mAlphaSurface.allocs==alloc);
 nsWindow child;child.mWindowType=eWindowType_child;child.mParent=&a;child.SetTransparencyMode(eTransparencyTransparent);assert(child.GetTransparencyMode()==eTransparencyTransparent);
 a.mBounds.width=6;a.ReallocateSurface();assert(a.mSurface.w==6&&a.mAlphaSurface.w==6&&a.mIsTransparent);
 a.mBounds.width=7;a.mAlphaSurface.fail=true;a.ReallocateSurface();assert(!a.mIsTransparent&&!native.alpha&&!a.mAlphaSurface.valid&&a.GetTransparencyMode()==eTransparencyOpaque);a.mAlphaSurface.fail=false;
 a.SetTransparencyMode(eTransparencyTransparent);assert(a.mIsTransparent);a.SetTransparencyMode(eTransparencyGlass);assert(!a.mIsTransparent&&!native.alpha&&!a.mAlphaSurface.valid);
 a.mIsDestroyed=true;a.SetTransparencyMode(eTransparencyTransparent);assert(!a.mIsTransparent);child.mIsDestroyed=true;assert(child.GetTransparencyMode()==eTransparencyOpaque);
 assert(closes==opens-1);puts("PASS native mode capability/OOM/failed-set/transition/child/resize/opaque/lifetime controls");
}
'''
clearstub=r'''
#include <cassert>
#include <vector>
struct Matrix{int n;Matrix(int v=0):n(v){}};
struct Rect{int x,y,width,height;Rect(int a,int b,int c,int d):x(a),y(b),width(c),height(d){}};
using LayoutDeviceIntRect=Rect;
struct Region{std::vector<Rect>rects;struct Iter{Region&r;unsigned i=0;bool Done(){return i==r.rects.size();}void Next(){++i;}Rect&Get(){return r.rects[i];}};Iter RectIter(){return Iter{*this};}};
struct DT{Matrix matrix{7};std::vector<Rect>cleared;Matrix GetTransform(){return matrix;}void SetTransform(Matrix m){matrix=m;}void ClearRect(Rect r){assert(matrix.n==0);cleared.push_back(r);}};
void test(bool mIsTransparent,DT*dt,Region&region){
'''
with tempfile.TemporaryDirectory(prefix='morphos-popup-alpha-') as folder:
 def run(name,s):
  file=Path(folder)/(name+'.cpp');exe=file.with_suffix('');file.write_text(s);subprocess.run(['c++','-std=c++14','-Wall','-Wextra','-Werror',str(file),'-o',str(exe)],check=True);subprocess.run([str(exe)],check=True)
 run('modes',state+mode+statecases)
 run('clear',clearstub+clear+'}\nint main(){DT dt;Region r{{Rect(3,4,5,6),Rect(20,30,2,1)}};test(false,&dt,r);assert(dt.cleared.empty()&&dt.matrix.n==7);test(true,&dt,r);assert(dt.cleared.size()==2&&dt.cleared[0].x==3&&dt.cleared[1].width==2&&dt.matrix.n==7);dt.cleared.clear();test(true,&dt,r);assert(dt.cleared.size()==2);}')
print('PASS actual transparent dirty-clear block (opaque no-op, repeated damage, matrix restore)')
