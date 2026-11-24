#!/usr/bin/env python3
"""Exercise production SVG filter scale and paint-target ownership methods."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
filter_source = (root / 'layout/svg/nsFilterInstance.cpp').read_text()
start = filter_source.index('nsFilterInstance::ComputeUserSpaceToFilterSpaceScale(')
end = filter_source.index('\n}', start) + 2
scale = filter_source[start:end]
source = (root / 'layout/svg/nsSVGIntegrationUtils.cpp').read_text()
start = source.index('class RegularFramePaintCallback :')
end = source.index('\n};', start) + 3
callback = source[start:end]
support = r'''
#include <cassert>
#include <cmath>
struct gfxSize {
  double width, height;
  gfxSize(double w=0, double h=0) : width(w), height(h) {}
};
struct gfxPoint {double x,y;gfxPoint operator-() const {return {-x,-y};}};
struct gfxMatrix {
  double sx=1,sy=1,x=0,y=0;
  gfxSize ScaleFactors(bool) const {return {std::abs(sx),std::abs(sy)};}
  gfxMatrix Translate(gfxPoint p) const {auto m=*this;m.x+=p.x;m.y+=p.y;return m;}
};
struct nsIFrame {};
struct nsIntRect {};
struct nsDisplayListBuilder {};
enum class DrawResult {SUCCESS};
struct gfxContext {gfxMatrix matrix;gfxMatrix CurrentMatrix() {return matrix;}
  void SetMatrix(gfxMatrix m) {matrix=m;}};
struct gfxContextMatrixAutoSaveRestore {
 gfxContext* c;gfxMatrix m;
 explicit gfxContextMatrixAutoSaveRestore(gfxContext* context):c(context),m(c->matrix){}
 ~gfxContextMatrixAutoSaveRestore() {c->matrix=m;}
};
template<class T>using RefPtr=T*;
struct BasicLayerManager;
struct LayerManager {
 gfxContext* target=nullptr;gfxMatrix painted;
 BasicLayerManager* AsBasicLayerManager();
 void EndTransaction(int,nsDisplayListBuilder*) {assert(target);painted=target->matrix;}
};
struct BasicLayerManager:LayerManager {
 gfxContext* GetTarget() {return target;}
 void SetTarget(gfxContext* c) {target=c;}
};
BasicLayerManager* LayerManager::AsBasicLayerManager(){return static_cast<BasicLayerManager*>(this);}
struct FrameLayerBuilder {enum {DrawPaintedLayer=0};};
struct nsSVGFilterPaintCallback {
 virtual DrawResult Paint(gfxContext&,nsIFrame*,const gfxMatrix&,const nsIntRect*)=0;
 virtual ~nsSVGFilterPaintCallback()=default;
};
struct nsFilterInstance {
 nsIFrame* mTargetFrame;
 gfxMatrix mPaintTransform;
 gfxSize mUserSpaceToFilterSpaceScale,mFilterSpaceToUserSpaceScale;
 bool ComputeUserSpaceToFilterSpaceScale();
};
bool
'''
checks = r'''
int main() {
 nsIFrame frame;
 nsFilterInstance f{};f.mTargetFrame=&frame;
 f.mPaintTransform.sx=5;f.mPaintTransform.sy=3;
 assert(f.ComputeUserSpaceToFilterSpaceScale());
 assert(f.mUserSpaceToFilterSpaceScale.width==5 && f.mUserSpaceToFilterSpaceScale.height==3);
 assert(std::abs(f.mFilterSpaceToUserSpaceScale.width-0.2)<1e-7);
 f.mPaintTransform.sx=0;assert(!f.ComputeUserSpaceToFilterSpaceScale());
 f.mPaintTransform.sx=-2;assert(f.ComputeUserSpaceToFilterSpaceScale());
 assert(f.mUserSpaceToFilterSpaceScale.width==2);
 f.mTargetFrame=nullptr;f.mPaintTransform.sy=0;
 assert(f.ComputeUserSpaceToFilterSpaceScale());
 assert(f.mUserSpaceToFilterSpaceScale.width==1 && f.mUserSpaceToFilterSpaceScale.height==1);
 BasicLayerManager manager;gfxContext oldTarget,offscreen;
 manager.SetTarget(&oldTarget);offscreen.matrix.x=20;offscreen.matrix.y=30;
 RegularFramePaintCallback cb(nullptr,&manager,gfxPoint{4,7});
 assert(cb.Paint(offscreen,&frame,gfxMatrix{},nullptr)==DrawResult::SUCCESS);
 assert(manager.GetTarget()==&oldTarget);
 assert(manager.painted.x==16 && manager.painted.y==23);
 assert(offscreen.matrix.x==20 && offscreen.matrix.y==30);
 manager.SetTarget(nullptr);
 cb.Paint(offscreen,&frame,gfxMatrix{},nullptr);
 assert(manager.GetTarget()==nullptr);
}
'''
with tempfile.TemporaryDirectory(prefix='svg-filters-') as temp:
    cpp = Path(temp) / 'check.cpp'
    exe = Path(temp) / 'check'
    cpp.write_text(support + scale + '\n' + callback + checks)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++14', '-Wall', '-Wextra',
                    '-Werror', '-Wno-unused-parameter', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: actual paint-scale selection, singular/null target handling, callback offsets and restored layer target/context')
