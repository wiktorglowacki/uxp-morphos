#!/usr/bin/env python3
"""Exercise actual snapshot, refresh and lifecycle methods with native doubles."""

from pathlib import Path
import ast, re, subprocess, tempfile, os

D = Path(__file__).resolve().parent
T = D / "test_popup_alpha.py"
s = (D.parent / "nsWindow.cpp").read_text()
header = (D.parent / "nsWindow.h").read_text()


def body(signature):
    a = s.index(signature)
    b = s.index("\n}", a) + 2
    return s[a:b]


old = ast.parse(T.read_text())
constants = {
    n.targets[0].id: ast.literal_eval(n.value)
    for n in old.body
    if isinstance(n, ast.Assign)
    and isinstance(n.targets[0], ast.Name)
    and isinstance(n.value, ast.Constant)
    and isinstance(n.value.value, str)
}
state = constants["state"].replace(
    "#include <vector>", "#include <vector>\n#include <cstdlib>"
)
state = state.replace(
    "Library* OpenLibrary(const char*,int version){assert(version==51);++opens;",
    "static void (*openHook)()=nullptr;Library* OpenLibrary(const char*,int version){assert(version==51);++opens;if(openHook)openHook();",
)
state = state.replace(
    "using ULONG=unsigned long;",
    r"""using ULONG=unsigned long;
struct DrawTarget{};
template<class T>using already_AddRefed=T*;
template<class T>struct RefPtr{T*p;RefPtr(T*x):p(x){}T*forget(){return p;}};
enum class BufferMode{BUFFER_NONE,BUFFERED};
struct LayerBounds{int MinX=0,MinY=0;};struct Layer{LayerBounds bounds;};struct RastPort{struct Layer*Layer=nullptr;};
static int blits=0,begins=0,ends=0;static std::vector<uint32_t> lastPixels;
static void MorphOSTrace(const char*,...){}
extern "C" void MorphOSGPUCallLine(const char*,...){}
extern "C" void MorphOSGPUCallLinesHeld(int){}
""",
)
state = state.replace(
    "struct Window{ULONG alpha=0;};",
    "struct Window{ULONG alpha=0;RastPort rp;RastPort*RPort=&rp;int LeftEdge=0,TopEdge=0,BorderLeft=0,BorderTop=0;};\nvoid BeginRefresh(Window*){++begins;}void EndRefresh(Window*,int value){assert(value==1);++ends;}",
)
a = state.index("struct LayoutDeviceIntRect{")
b = state.index("\nstruct Manager", a)
state = (
    state[:a]
    + r"""
struct LayoutDeviceIntRect{int x,y,width,height;LayoutDeviceIntRect(int a,int b,int c,int d):x(a),y(b),width(c),height(d){}bool IsEmpty()const{return width<=0||height<=0;}LayoutDeviceIntRect ToUnknownRect()const{return *this;}static LayoutDeviceIntRect FromUnknownRect(const LayoutDeviceIntRect&r){return r;}};
using IntRect=LayoutDeviceIntRect;
template<class T,size_t N>struct AutoTArray{std::vector<T>v;void AppendElement(const T&x){v.push_back(x);}bool IsEmpty()const{return v.empty();}const T*Elements()const{return v.data();}size_t Length()const{return v.size();}};
// Overlay plane detached throughout: its region operations must not run.
struct LayoutDeviceIntRegion{std::vector<LayoutDeviceIntRect>v;LayoutDeviceIntRegion(){}LayoutDeviceIntRegion(LayoutDeviceIntRect r):v{r}{}void Sub(const LayoutDeviceIntRegion&,const LayoutDeviceIntRect&){assert(!"overlay key exclusion");}bool Contains(const LayoutDeviceIntRect&)const{assert(!"overlay key rect");return false;}struct Iter{const std::vector<LayoutDeviceIntRect>&v;size_t i=0;Iter(const std::vector<LayoutDeviceIntRect>&x):v(x){}bool Done(){return i==v.size();}void Next(){++i;}const LayoutDeviceIntRect&Get(){return v[i];}};Iter RectIter()const{return Iter(v);}};
static void (*uploadHook)()=nullptr;
struct Surface;struct BitMap{Surface*owner;};
#define MEMF_LARGEST 0
static unsigned long AvailMem(int){return 0;}
// Resize allocates into a fresh local surface, so an injected main-surface
// failure has to be global; Swap moves pixels but keeps BitMap ownership.
static bool failNextSurface=false;
struct Surface{bool valid=true,fail=false,locked=false,uploadFail=false,copyFail=false;int w=4,h=4,allocs=0,frees=0,uploads=0,copies=0;std::vector<uint32_t>ram=std::vector<uint32_t>(16,0),native=ram;DrawTarget dt;struct BitMap bm{this};
 bool IsValid()const{return valid;}int Width(){return w;}int Height(){return h;}bool IsLocked()const{return locked;}bool Lock(){if(!valid||locked)return false;locked=true;return true;}void Unlock(){locked=false;}::DrawTarget*DrawTarget(){return &dt;}struct BitMap*BitMap(){return &bm;}
 bool Allocate(void*,int x,int y,const void* =nullptr,bool =true){++allocs;w=x;h=y;valid=!fail&&!failNextSurface;failNextSurface=false;ram.assign(x*y,0);native.assign(x*y,0);return valid;}void TrimGpuCache(){}void Free(){++frees;valid=false;locked=false;}
 void Swap(Surface&o){std::swap(valid,o.valid);std::swap(locked,o.locked);std::swap(w,o.w);std::swap(h,o.h);ram.swap(o.ram);native.swap(o.native);}
 bool UploadRect(LayoutDeviceIntRect r){return UploadRects(&r,1);}
 bool UploadRects(const LayoutDeviceIntRect*rs,size_t n){++uploads;if(!valid||locked||uploadFail||!rs||n==0)return false;for(size_t i=0;i<n;++i){const auto&r=rs[i];if(r.x<0||r.y<0||r.x+r.width>w||r.y+r.height>h)return false;}for(size_t i=0;i<n;++i){const auto&r=rs[i];for(int y=r.y;y<r.y+r.height;++y)for(int x=r.x;x<r.x+r.width;++x)native[y*w+x]=ram[y*w+x];}if(uploadHook)uploadHook();return true;}
 bool CopyStraightAlphaRect(Surface&d,LayoutDeviceIntRect r){++copies;if(!valid||!d.valid||locked||d.locked||copyFail||w!=d.w||h!=d.h)return false;for(int y=r.y;y<r.y+r.height;++y)for(int x=r.x;x<r.x+r.width;++x)d.ram[y*w+x]=ram[y*w+x]^0x80000000u;return true;}
};
struct PaintWall{};struct AutoPaintWall{explicit AutoPaintWall(PaintWall&){}};static PaintWall sPresentWall,sUploadWall,sBlitWall;
static bool PaintWallEnabled(){return false;}static void PaintWallDamage(int,int){}static bool OverlayExcludeKey(){return false;}
static void BltBitMapRastPort(BitMap*b,int,int,RastPort*,int,int,int,int,int){++blits;lastPixels=b->owner->native;}
namespace mozilla{namespace widget{using WindowSurfaceMorphOS=::Surface;}}
using mozilla::widget::WindowSurfaceMorphOS;
"""
    + state[b:]
)
helper = re.search(r"void InvalidateNativeSnapshot\(\) \{[^}]+\}", header).group()
mock = "void InvalidateNativeSnapshot(){mNativeSnapshotCurrent=false;++mNativeSnapshotGeneration;}"
assert state.count(mock) == 1
state = state.replace(mock, helper)
state = state.replace(
    "bool ReallocateSurface(WindowSurfaceMorphOS* aPrepared=nullptr);};",
    "bool ReallocateSurface(WindowSurfaceMorphOS* aPrepared=nullptr);bool mOverlayAttached=false,mOverlayKeyOnNative=false,mOverlayExcludeKey=false,mOverlayLive=false;LayoutDeviceIntRect mOverlayDest{0,0,0,0};using DrawTarget=::DrawTarget;already_AddRefed<DrawTarget> StartRemoteDrawingInRegion(LayoutDeviceIntRegion&,BufferMode*);void BlitRegionLocked(const LayoutDeviceIntRegion&,bool=true);void RefreshCase();};",
)
methods = "\n".join(
    body(x)
    for x in [
        "void\nnsWindow::SetTransparencyMode(",
        "nsTransparencyMode\nnsWindow::GetTransparencyMode()",
        "bool\nnsWindow::ReallocateSurface(",
        "already_AddRefed<nsWindow::DrawTarget>\nnsWindow::StartRemoteDrawingInRegion(",
        "void\nnsWindow::BlitRegionLocked(",
    ]
)
a = s.index("    case IDCMP_REFRESHWINDOW:")
b = s.index("    case IDCMP_NEWSIZE:", a)
methods += (
    "\nvoid nsWindow::RefreshCase(){switch(1){\n"
    + s[a:b].replace("case IDCMP_REFRESHWINDOW:", "case 1:")
    + "}}\n"
)
existing = constants["statecases"].replace(
    "int main(){", "static void ExistingModeCases(){", 1
)
cases = r"""
static void PaintBegin(nsWindow&w){LayoutDeviceIntRegion r({0,0,w.mSurface.w,w.mSurface.h});BufferMode b;assert(w.StartRemoteDrawingInRegion(r,&b));assert(!w.mNativeSnapshotCurrent&&b==BufferMode::BUFFER_NONE);}
static LayoutDeviceIntRegion Full(nsWindow&w){return LayoutDeviceIntRegion({0,0,w.mSurface.w,w.mSurface.h});}
static nsWindow* hooked=nullptr;static void NestedPaint(){uploadHook=nullptr;PaintBegin(*hooked);hooked->mSurface.ram[0]=42;hooked->mSurface.Unlock();}
static void NestedRefresh(){openHook=nullptr;hooked->RefreshCase();}
int main(){ExistingModeCases();Window native;nsWindow w;w.mWindow=&native;w.mWindowType=eWindowType_popup;
 assert(!w.mNativeSnapshotCurrent);w.mSurface.ram.assign(16,7);w.RefreshCase();assert(w.mNativeSnapshotCurrent&&w.mSurface.native==w.mSurface.ram);int uploads=w.mSurface.uploads;w.RefreshCase();w.RefreshCase();assert(w.mSurface.uploads==uploads);
 PaintBegin(w);w.mSurface.ram[0]=8;w.mSurface.Unlock();w.BlitRegionLocked(LayoutDeviceIntRegion({0,0,1,1}));assert(!w.mNativeSnapshotCurrent);w.RefreshCase();assert(w.mNativeSnapshotCurrent&&w.mSurface.native==w.mSurface.ram);
 PaintBegin(w);w.mSurface.ram[1]=9;int presented=blits;w.RefreshCase();assert(blits==presented&&!w.mNativeSnapshotCurrent);w.mSurface.Unlock();w.mSurface.uploadFail=true;w.mOverlayLive=true;w.BlitRegionLocked(Full(w));assert(!w.mNativeSnapshotCurrent&&blits==presented&&!w.mOverlayLive);w.mSurface.uploadFail=false;w.RefreshCase();assert(w.mNativeSnapshotCurrent&&w.mSurface.native==w.mSurface.ram);
 // One full success plus a later rejected rectangle cannot certify coherence.
  auto mixed=Full(w);mixed.v.push_back({-1,0,1,1});presented=blits;w.BlitRegionLocked(mixed);assert(!w.mNativeSnapshotCurrent&&blits==presented);w.RefreshCase();assert(w.mNativeSnapshotCurrent);
 // A deferred invalidation changes no RAM: cache reuse must remain safe.
 uploads=w.mSurface.uploads;w.Invalidate({0,0,4,4});w.RefreshCase();assert(w.mNativeSnapshotCurrent&&w.mSurface.uploads==uploads);
 w.SetTransparencyMode(eTransparencyTransparent);assert(w.mIsTransparent&&!w.mNativeSnapshotCurrent);w.RefreshCase();assert(w.mNativeSnapshotCurrent&&lastPixels==w.mAlphaSurface.ram);int copies=w.mSurface.copies,alphaUploads=w.mAlphaSurface.uploads;w.RefreshCase();assert(w.mSurface.copies==copies&&w.mAlphaSurface.uploads==alphaUploads);
 PaintBegin(w);w.mSurface.ram[2]=10;w.mSurface.Unlock();w.mSurface.copyFail=true;presented=blits;w.RefreshCase();assert(!w.mNativeSnapshotCurrent&&blits==presented);w.mSurface.copyFail=false;w.RefreshCase();assert(w.mNativeSnapshotCurrent&&lastPixels==w.mAlphaSurface.ram);
 w.SetTransparencyMode(eTransparencyOpaque);assert(!w.mIsTransparent&&!w.mNativeSnapshotCurrent);w.RefreshCase();assert(w.mNativeSnapshotCurrent&&lastPixels==w.mSurface.ram);
 // Same-size no-op keeps coherence; resize/failure/new storage never does.
 w.ReallocateSurface();assert(w.mNativeSnapshotCurrent);w.mBounds.width=5;w.ReallocateSurface();assert(!w.mNativeSnapshotCurrent);w.RefreshCase();assert(w.mNativeSnapshotCurrent);
 // Failure-atomic resize: OOM keeps the coherent old buffer, which refresh
 // presents again without an upload; the next resize adopts new storage.
 w.mBounds.width=6;failNextSurface=true;assert(!w.ReallocateSurface());assert(w.mNativeSnapshotCurrent&&w.mSurface.IsValid()&&w.mSurface.w==5);uploads=w.mSurface.uploads;presented=blits;w.RefreshCase();assert(blits==presented+1&&w.mSurface.uploads==uploads);assert(w.ReallocateSurface()&&!w.mNativeSnapshotCurrent&&w.mSurface.w==6);w.RefreshCase();assert(w.mNativeSnapshotCurrent&&w.mSurface.native==w.mSurface.ram);
 w.InvalidateNativeSnapshot();hooked=&w;uploadHook=NestedPaint;int beforeNestedBlits=blits;w.mOverlayLive=true;w.RefreshCase();assert(blits==beforeNestedBlits&&!w.mOverlayLive&&!w.mNativeSnapshotCurrent&&w.mSurface.native!=w.mSurface.ram);w.RefreshCase();assert(w.mNativeSnapshotCurrent&&w.mSurface.native==w.mSurface.ram);
 haveLibrary=false;openHook=NestedRefresh;w.SetTransparencyMode(eTransparencyTransparent);assert(!w.mIsTransparent&&!w.mNativeSnapshotCurrent);haveLibrary=true;w.RefreshCase();assert(w.mNativeSnapshotCurrent);
 assert(begins==ends);puts("PASS actual refresh/full-sync/partial/failure/active-paint/deferred/mode/alpha/resize/OOM paths; repeated coherent refresh uploads=0; nested paint aborts blit; nested refresh invalidated on failed transition");}
"""
# Constructor/destruction invalidation and unchanged end-paint release are source-pinned.
assert ", mNativeSnapshotCurrent(false)" in s
assert body("void\nnsWindow::Destroy()").index("InvalidateNativeSnapshot()") < body(
    "void\nnsWindow::Destroy()"
).index("mSurface.Free()")
assert "mSurface.Unlock();" in body("void\nnsWindow::EndRemoteDrawingInRegion(")
cpp = state + "\n" + methods + "\n" + existing + "\n" + cases
with tempfile.TemporaryDirectory(prefix="refresh-coherence-") as folder:
    p = Path(folder)
    (p / "check.cpp").write_text(cpp)
    command = [
        "clang++",
        "-std=c++11",
        "-O1",
        "-g",
        "-fsanitize=address,undefined",
        str(p / "check.cpp"),
        "-o",
        str(p / "check"),
    ]
    b = subprocess.run(command, capture_output=True, text=True)
    assert b.returncode == 0, b.stderr
    r = subprocess.run(
        [str(p / "check")],
        capture_output=True,
        text=True,
        env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1"},
    )
    assert r.returncode == 0, r.stdout + r.stderr
print(r.stdout, end="")
# The same test must reject a full upload that is certified after nested paint.
bad = cpp.replace(
    "uploadedFullImage && !failed &&\n      mNativeSnapshotGeneration == snapshotGeneration;",
    "uploadedFullImage && !failed;",
)
# The upload loop and the blit loop each recheck the generation.
for checks in [
    "    if (mNativeSnapshotGeneration != snapshotGeneration) {\n      InvalidateNativeSnapshot();\n      // The key may not have reached the glass: no pushes until a paint.\n      mOverlayLive = false;\n      return;\n    }\n",
    "      if (mNativeSnapshotGeneration != snapshotGeneration) {\n        InvalidateNativeSnapshot();\n        // The key may not have reached the glass: no pushes until a paint.\n        mOverlayLive = false;\n        return;\n      }\n",
]:
    assert bad.count(checks) == 1
    bad = bad.replace(checks, "")
with tempfile.TemporaryDirectory(prefix="refresh-coherence-negative-") as folder:
    p = Path(folder)
    (p / "check.cpp").write_text(bad)
    b = subprocess.run(
        [
            "clang++",
            "-std=c++11",
            "-O1",
            "-g",
            "-fsanitize=address,undefined",
            str(p / "check.cpp"),
            "-o",
            str(p / "check"),
        ],
        capture_output=True,
        text=True,
    )
    assert b.returncode == 0, b.stderr
    r = subprocess.run(
        [str(p / "check")],
        capture_output=True,
        text=True,
        env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1"},
    )
    assert r.returncode != 0 and "beforeNestedBlits" in r.stderr, r.stdout + r.stderr
    print("PASS negative control: nested paint cannot certify stale pixels")
