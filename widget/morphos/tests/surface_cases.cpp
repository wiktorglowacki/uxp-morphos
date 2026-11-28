using mozilla::widget::WindowSurfaceMorphOS;
using mozilla::gfx::IntRect;
using mozilla::gfx::SourceSurfaceCairo;
static Screen screen;
static void Balanced() {
  assert(!nativeLocked && nativeLocks==nativeUnlocks && bitsLocks==bitsUnlocks);
}
static void Fill(WindowSurfaceMorphOS& s) {
  auto* dt=s.DrawTarget();
  uint8_t* pixels=nullptr; int32_t stride=0; mozilla::gfx::IntSize size;
  mozilla::gfx::SurfaceFormat format;
  assert(dt->LockBits(&pixels,&size,&stride,&format));
  for (int y=0;y<s.Height();++y) for (int x=0;x<s.Width();++x)
    reinterpret_cast<uint32_t*>(pixels+y*stride)[x]=0xff000000u | (y*100+x*11+7);
  dt->ReleaseBits(pixels);
}
static void SnapEqual(SourceSurfaceCairo* s,const std::vector<uint8_t>& before) {
  cairo_surface_flush(s->Surface());
  assert(cairo_surface_status(s->Surface())==CAIRO_STATUS_SUCCESS);
  assert(!memcmp(cairo_image_surface_get_data(s->Surface()),before.data(),before.size()));
}
static std::vector<uint8_t> Pixels(WindowSurfaceMorphOS& s) {
  auto* p=s.DrawTarget()->Pixels();
  return {p,p+s.DrawTarget()->Stride()*s.Height()};
}
static void UploadAndCompare(WindowSurfaceMorphOS& s,IntRect r) {
  auto* b=s.BitMap(); auto expected=b->bytes;
  for (int y=r.y;y<r.y+r.height;y++)
    memcpy(expected.data()+32+y*b->stride+r.x*4,
           s.DrawTarget()->Pixels()+y*s.DrawTarget()->Stride()+r.x*4,r.width*4);
  assert(s.UploadRect(r)); assert(expected==b->bytes); Balanced();
}
static void FriendSnapRows(SourceSurfaceCairo* snapshot,const std::vector<uint8_t>& before,int stride,int width,int height) {
  cairo_surface_flush(snapshot->Surface());
  auto* p=cairo_image_surface_get_data(snapshot->Surface());
  auto actualStride=cairo_image_surface_get_stride(snapshot->Surface());
  for(int y=0;y<height;++y) assert(!memcmp(p+y*actualStride,before.data()+y*stride,width*4));
}
static void FriendCases() {
  BitMap screenBitmap(1,1);screenBitmap.format=PIXFMT_BGRA32;screen.RastPort.BitMap=&screenBitmap;
  {
    WindowSurfaceMorphOS s;allocationPlan={PIXFMT_BGRA32};allocationAt=0;
    ramPadding=12;assert(s.Allocate(&screen,13,4));ramPadding=0;
    assert(s.mFriendUpload && s.BitMap()->format==PIXFMT_BGRA32);
    assert(allocationFlags.back()&BMF_DISPLAYABLE);
    Fill(s);auto before=Pixels(s);auto expected=s.BitMap()->bytes;
    auto sourceSnapshot=s.DrawTarget()->Snapshot();
    for(int y=1;y<3;++y)for(int x=2;x<10;++x)for(int c=0;c<4;++c)
      expected[32+y*s.BitMap()->stride+x*4+c]=before[y*s.DrawTarget()->Stride()+x*4+3-c];
    auto locks=nativeLocks, uploads=uploadCalls, waits=waitCalls;
    assert(s.UploadRect({2,1,8,2}));assert(uploadCalls==uploads+1 && nativeLocks==locks);
    assert(waitCalls==waits+2 && !uploadPending && !s.DrawTarget()->HasBits());
    assert(s.BitMap()->bytes==expected && Pixels(s)==before);FriendSnapRows(sourceSnapshot,before,64,13,4);
    // The native API count is empirically unreliable; output/bounds/lifetime
    // determine this path, never a made-up short-count error contract.
    for(int reported:{0,15,16,INT32_MAX}) {
      uploadCount=reported;assert(s.UploadRect({2,1,8,2}));
      assert(s.BitMap()->bytes==expected && Pixels(s)==before);
    }
    uploadCount=-1;
    assert(!uploadPending && !s.DrawTarget()->HasBits());
    auto* dt=s.DrawTarget();dt->overrideStride=65536;uploads=uploadCalls;
    assert(!s.UploadRect({2,1,8,2}) && uploads==uploadCalls && !dt->HasBits());dt->overrideStride=0;
    s.Free();assert(!s.mFriendUpload);FriendSnapRows(sourceSnapshot,before,64,13,4);Balanced();
  }
  {
    // Planar, unsupported format and allocation failure select ARGB fallback.
    for(int rejected:std::vector<int>{-1,PIXFMT_RGBA32,PIXFMT_ARGB32,0}) {
      WindowSurfaceMorphOS s;allocationPlan={rejected,PIXFMT_ARGB32};allocationAt=0;
      assert(s.Allocate(&screen,7,4) && !s.mFriendUpload);
      Fill(s);UploadAndCompare(s,{1,1,3,2});
    }
    // A real padded Cairo stride outside UWORD avoids friend allocation entirely.
    ramPadding=65520;allocationPlan={PIXFMT_ARGB32};allocationAt=0;allocationFlags.clear();
    WindowSurfaceMorphOS s;assert(s.Allocate(&screen,7,1));ramPadding=0;
    // Software default: no GPU reference, and no context switch (MakeCurrent asserts).
    assert(s.DrawTarget() && !s.GpuDrawTarget());
    assert(!s.mFriendUpload && allocationFlags.size()==1 && !(allocationFlags[0]&BMF_DISPLAYABLE));
    Fill(s);UploadAndCompare(s,{0,0,7,1});
    WindowSurfaceMorphOS wide;allocationPlan={PIXFMT_ARGB32};allocationAt=0;allocationFlags.clear();
    assert(wide.Allocate(&screen,16384,1) && !wide.mFriendUpload);
    assert(allocationFlags.size()==1 && !(allocationFlags[0]&BMF_DISPLAYABLE));
    Fill(wide);UploadAndCompare(wide,{16383,0,1,1});
    // Non-BGRA32 screens skip BMF_DISPLAYABLE allocation entirely.
    screenBitmap.format=PIXFMT_LUT8;
    WindowSurfaceMorphOS nonBgra;allocationPlan={PIXFMT_ARGB32};allocationAt=0;allocationFlags.clear();
    assert(nonBgra.Allocate(&screen,7,4) && !nonBgra.mFriendUpload);
    assert(allocationFlags.size()==1 && !(allocationFlags[0]&BMF_DISPLAYABLE));
    screenBitmap.format=PIXFMT_BGRA32;
  }
  {
    // Popup conversion remains CPU-owned and source-premultiplied; upload only
    // converts the selected straight-alpha image, including held snapshots.
    WindowSurfaceMorphOS src,dst;allocationPlan={PIXFMT_BGRA32,PIXFMT_BGRA32};allocationAt=0;
    assert(src.Allocate(&screen,4,2)&&dst.Allocate(&screen,4,2));
    uint8_t* p;int32_t stride;mozilla::gfx::IntSize size;mozilla::gfx::SurfaceFormat format;
    assert(src.DrawTarget()->LockBits(&p,&size,&stride,&format));
    for(int y=0;y<2;++y)for(int x=0;x<4;++x){auto* q=p+y*stride+x*4;q[0]=128;q[1]=32+x;q[2]=64;q[3]=8;}
    src.DrawTarget()->ReleaseBits(p);auto before=Pixels(src),oldDestination=Pixels(dst);
    auto heldSource=src.DrawTarget()->Snapshot(),heldDestination=dst.DrawTarget()->Snapshot();
    assert(src.CopyStraightAlphaRect(dst,{0,0,4,2}));assert(Pixels(src)==before);
    assert(dst.UploadRect({0,0,4,2}));auto straight=Pixels(dst);
    for(int y=0;y<2;++y)for(int x=0;x<4;++x)for(int c=0;c<4;++c)
      assert(dst.BitMap()->base[y*dst.BitMap()->stride+x*4+c]==straight[y*dst.DrawTarget()->Stride()+x*4+3-c]);
    src.Free();dst.Free();SnapEqual(heldSource,before);SnapEqual(heldDestination,oldDestination);
  }
  allocationPlan.clear();allocationAt=0;screen.RastPort.BitMap=nullptr;
  Balanced();assert(allocations==releases);puts("PASS friend dirty conversion/advisory-count/wait/lifetime/UWORD/fallback/popup source/snapshot controls");
}

int main() {
 FriendCases();
  setvbuf(stdout,nullptr,_IONBF,0);
  {
    // Preserve the allocation/fallback/format controls from the bitmap-backed
    // predecessor; only actual UploadRect now holds the native lock.
    WindowSurfaceMorphOS s;
    auto outstanding=allocations-releases;
    allocationPlan={-1}; allocationAt=0;
    assert(!s.Allocate(&screen,3,2)); assert(!s.IsValid() && badQueries==0);
    assert(allocations-releases==outstanding);
    for (int format:std::vector<int>{PIXFMT_BGRA32,PIXFMT_RGBA32,PIXFMT_LUT8,99}) {
      allocationPlan={0,format}; allocationAt=0; allocationFlags.clear();
      auto frees=releases, waits=waitCalls;
      assert(!s.Allocate(&screen,3,2));
      assert(!s.IsValid() && !s.DrawTarget() && !s.Width() && !s.Height());
      assert(releases==frees+1 && waitCalls==waits+1);
      assert(allocationFlags.size()==2 && (allocationFlags[0]&BMF_SPECIALFMT) &&
        !(allocationFlags[1]&BMF_SPECIALFMT));
    }
    allocationPlan={0,PIXFMT_ARGB32}; allocationAt=0;
    assert(s.Allocate(&screen,3,2));
    auto* retained=s.DrawTarget(); auto factories=factoryCalls;
    assert(s.Lock()); s.Unlock(); assert(s.DrawTarget()==retained && factoryCalls==factories);
    auto* original=s.BitMap()->base; auto stride=s.BitMap()->stride;
    // A changed native mapping/stride must not reconstruct the owned RAM target.
    s.BitMap()->base=original+4; s.BitMap()->stride=stride-4;
    assert(s.UploadRect({0,0,3,1}) && s.DrawTarget()==retained && factoryCalls==factories);
    s.BitMap()->base=original; s.BitMap()->stride=stride;
    allocationPlan={-1}; allocationAt=0;
    assert(!s.Allocate(&screen,3,2));
    assert(!s.IsLocked() && !s.IsValid() && !s.DrawTarget() && !s.Width() && !s.Height());
    allocationPlan.clear(); allocationAt=0;
    invalidTarget=true; assert(!s.Allocate(&screen,3,2)); invalidTarget=false;
    assert(!s.IsValid() && !s.DrawTarget() && allocations-releases==outstanding);
    assert(s.Allocate(&screen,3,2));
    s.Free(); assert(!s.IsValid() && !s.DrawTarget() && !s.IsLocked());
    Balanced(); puts("PASS planar/format/fallback/invalid-target/reallocation and stable owned-RAM target controls");
  }
  {
    WindowSurfaceMorphOS s;
    assert(!s.Allocate(nullptr,7,4)); assert(!s.Allocate(&screen,0,4));
    assert(!s.Allocate(&screen,7,0)); assert(!s.Allocate(&screen,INT32_MAX,4));
    failBitmap=true; assert(!s.Allocate(&screen,7,4)); failBitmap=false;
    unsigned before=allocations-releases;
    failTarget=true; assert(!s.Allocate(&screen,7,4)); failTarget=false;
    assert(allocations-releases==before && !s.IsValid() && !s.DrawTarget());
    assert(s.Allocate(&screen,7,4));
    for (auto c:Pixels(s)) assert(c==0);
    auto locks=nativeLocks;
    assert(s.Lock()); assert(!s.Lock()); assert(!s.UploadRect({0,0,7,4}));
    s.Unlock(); s.Unlock(); assert(nativeLocks==locks);
    Fill(s);
    UploadAndCompare(s,{1,1,3,2}); // Untouched pixels, row padding and both guards.
    UploadAndCompare(s,{6,3,1,1}); // Last word, last row.
    UploadAndCompare(s,{0,0,7,4}); // Full buffer.
    const IntRect bad[]={{0,0,0,1},{0,0,1,0},{0,0,-1,1},{-1,0,1,1},{0,-1,1,1},
      {7,0,1,1},{0,4,1,1},{6,3,2,1},{6,3,1,2},{1,1,INT32_MAX,1},{1,1,1,INT32_MAX},
      {INT32_MAX,0,INT32_MAX,1},{INT32_MIN,0,INT32_MAX,1}};
    auto bytes=s.BitMap()->bytes; auto attempts=nativeAttempts;
    for (auto r:bad) assert(!s.UploadRect(r));
    assert(bytes==s.BitMap()->bytes && nativeAttempts==attempts);
    puts("PASS allocation failures, zero RAM, logical lock, dirty bounds and padding/guard canaries");

    auto* b=s.BitMap(); auto* base=b->base; auto stride=b->stride;
    auto reject=[&]() {
      auto before=b->bytes; auto locks=nativeLocks; auto unlocks=nativeUnlocks;
      assert(!s.UploadRect({0,0,7,4})); assert(before==b->bytes);
      assert(nativeLocks==locks+1 && nativeUnlocks==unlocks+1);
      assert(!s.DrawTarget()->HasBits()); Balanced();
    };
    b->base=nullptr; reject(); b->base=base+1; reject(); b->base=base;
    b->stride=0; reject(); b->stride=24; reject(); b->stride=29; reject();
    b->stride=UINT32_MAX; reject(); b->stride=0x80000000u; reject();
    if (SIZE_MAX==UINT32_MAX) { b->stride=0x7ffffffcu; reject(); }
    b->stride=stride;
    for (int format:std::vector<int>{PIXFMT_BGRA32,PIXFMT_RGBA32,PIXFMT_LUT8,99}) {
      b->format=uint32_t(format); reject();
    }
    b->format=PIXFMT_ARGB32;
    b->lockFails=true; auto unlocks=nativeUnlocks; assert(!s.UploadRect({0,0,7,4}));
    assert(nativeUnlocks==unlocks && !s.DrawTarget()->HasBits()); b->lockFails=false;
    Balanced(); puts("PASS native null/unaligned/short/odd/large/wrong-format metadata and failed lock");

    auto* dt=s.DrawTarget();
    auto sourceReject=[&]() {
      auto before=b->bytes; auto locks=nativeAttempts;
      assert(!s.UploadRect({0,0,7,4})); assert(before==b->bytes && nativeAttempts==locks);
      assert(!dt->HasBits()); Balanced();
    };
    dt->failBits=true; sourceReject(); dt->failBits=false;
    dt->overrideFormat=true; sourceReject(); dt->overrideFormat=false;
    dt->overrideSize=true; sourceReject(); dt->overrideSize=false;
    dt->offsetData=true; sourceReject(); dt->offsetData=false;
    dt->nullData=true; sourceReject(); dt->nullData=false;
    for (int badStride:{-4,1,24,29}) { dt->overrideStride=badStride; sourceReject(); }
    if (SIZE_MAX==UINT32_MAX) { dt->overrideStride=0x7ffffffc; sourceReject(); }
    dt->overrideStride=0;
    UploadAndCompare(s,{0,0,7,4});
    puts("PASS borrowed Cairo pixels validate exact native-word alias, size, base and stride");
  }
  Balanced(); assert(allocations==releases);
  {
    const int w=256,h=256,padding=12;
    ramPadding=padding;
    WindowSurfaceMorphOS src,dst;
    assert(src.Allocate(&screen,w,h) && dst.Allocate(&screen,w,h));
    ramPadding=0;
    auto* source=src.DrawTarget(); auto* destination=dst.DrawTarget();
    uint8_t* p=nullptr; int32_t stride=0; mozilla::gfx::IntSize size;
    mozilla::gfx::SurfaceFormat format;
    assert(source->LockBits(&p,&size,&stride,&format));
    assert(stride==w*4+padding);
    memset(p,0x72,size_t(stride)*h);
    for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
      auto* pixel=p+y*stride+x*4;
      pixel[0]=y;pixel[1]=x;pixel[2]=255-x;pixel[3]=x/2;
    }
    source->ReleaseBits(p);
    auto resetDestination=[&]() {
      assert(destination->LockBits(&p,&size,&stride,&format));
      memset(p,0xa5,size_t(stride)*h); destination->ReleaseBits(p);
    };
    resetDestination(); auto before=Pixels(src);
    assert(src.CopyStraightAlphaRect(dst,{0,0,w,h}) && Pixels(src)==before);
    auto actual=Pixels(dst); unsigned checked=0;
    for (int y=0;y<h;++y) {
      for (int x=0;x<w;++x) {
        auto* a=&before[y*stride+x*4];auto* b=&actual[y*stride+x*4];assert(a[0]==b[0]);
        for (int c=1;c<4;++c) assert(b[c]==(a[0]?std::min(255u,unsigned(a[c])*255/a[0]):0));
        ++checked;
      }
      for (int x=w*4;x<stride;++x) assert(actual[y*stride+x]==0xa5);
    }
    resetDestination(); assert(src.CopyStraightAlphaRect(dst,{7,9,13,11}));
    actual=Pixels(dst);
    for (int y=0;y<h;++y) for (int x=0;x<stride;++x)
      if (y<9 || y>=20 || x<7*4 || x>=20*4) assert(actual[y*stride+x]==0xa5);
    auto saved=Pixels(dst);
    for (auto r:std::vector<IntRect>{{-1,0,1,1},{0,0,0,1},{w-1,h-1,2,2},{1,0,INT32_MAX,1}})
      assert(!src.CopyStraightAlphaRect(dst,r));
    assert(!src.CopyStraightAlphaRect(src,{0,0,1,1}));
    source->failBits=true; assert(!src.CopyStraightAlphaRect(dst,{0,0,1,1}));source->failBits=false;
    destination->failBits=true;assert(!src.CopyStraightAlphaRect(dst,{0,0,1,1}));destination->failBits=false;
    assert(src.Lock());assert(!src.CopyStraightAlphaRect(dst,{0,0,1,1}));src.Unlock();
    assert(dst.Lock());assert(!src.CopyStraightAlphaRect(dst,{0,0,1,1}));assert(!src.IsLocked());dst.Unlock();
    dst.mWidth=1;assert(!src.CopyStraightAlphaRect(dst,{0,0,1,1}));dst.mWidth=w;
    assert(Pixels(src)==before && Pixels(dst)==saved && !src.IsLocked() && !dst.IsLocked());
    Balanced();printf("PASS %u alpha/channel pixels with generated table, padded dirty RAM, source nonmutation and failures\n",checked);
  }
  {
    WindowSurfaceMorphOS src,dst;
    assert(src.Allocate(&screen,4,1) && dst.Allocate(&screen,4,1));
    const uint8_t input[]={0,99,22,11, 128,0,64,128, 255,12,34,56, 1,2,0,255};
    const uint8_t expected[]={0,0,0,0, 128,0,127,255, 255,12,34,56, 1,255,0,255};
    memcpy(src.DrawTarget()->Pixels(),input,sizeof(input));
    auto before=Pixels(src); auto nativeBefore=nativeAttempts;
    assert(src.CopyStraightAlphaRect(dst,{0,0,4,1}));
    assert(Pixels(src)==before && !memcmp(dst.DrawTarget()->Pixels(),expected,sizeof(expected)));
    assert(nativeAttempts==nativeBefore); Balanced();
    assert(!src.CopyStraightAlphaRect(src,{0,0,4,1}));
    assert(!src.CopyStraightAlphaRect(dst,{-1,0,4,1}));
    assert(!src.CopyStraightAlphaRect(dst,{1,0,INT32_MAX,1}));
    assert(dst.Lock()); assert(!src.CopyStraightAlphaRect(dst,{0,0,4,1}));
    assert(!src.IsLocked() && dst.IsLocked()); dst.Unlock();
    dst.DrawTarget()->failBits=true; assert(!src.CopyStraightAlphaRect(dst,{0,0,4,1}));
    dst.DrawTarget()->failBits=false;
    assert(!src.IsLocked() && !dst.IsLocked() && !src.DrawTarget()->HasBits());
    Balanced(); puts("PASS premultiplied source nonmutation, alpha 0/partial/255/saturation and copy failure cleanup");
  }
  {
    WindowSurfaceMorphOS src,dst;
    assert(src.Allocate(&screen,8,8) && dst.Allocate(&screen,8,8));
    Fill(src); Fill(dst);
    auto sourceBefore=Pixels(src), destinationBefore=Pixels(dst);
    auto sourceSnapshot=src.DrawTarget()->Snapshot();
    auto destinationSnapshot=dst.DrawTarget()->Snapshot();
    assert(src.CopyStraightAlphaRect(dst,{0,0,8,8}));
    SnapEqual(sourceSnapshot,sourceBefore); SnapEqual(destinationSnapshot,destinationBefore);
    assert(Pixels(src)==sourceBefore);
    auto retainedTarget=src.mDrawTarget;
    auto after=src.DrawTarget()->Snapshot();
    src.Free(); dst.Free();
    SnapEqual(sourceSnapshot,sourceBefore); SnapEqual(destinationSnapshot,destinationBefore);
    SnapEqual(after,sourceBefore);
    assert(retainedTarget->IsValid());
    for (int i=0;i<64;i++) assert(reinterpret_cast<uint32_t*>(retainedTarget->Pixels())[i]==
      reinterpret_cast<const uint32_t*>(sourceBefore.data())[i]);
    retainedTarget=nullptr; Balanced();
    puts("PASS held source/destination snapshots across raw writes and Free; owned retained target storage");
  }
  {
    WindowSurfaceMorphOS s; assert(s.Allocate(&screen,8,8)); Fill(s);
    auto before=Pixels(s); assert(s.Lock()); auto held=s.DrawTarget()->Snapshot();
    s.Unlock(); memset(s.DrawTarget()->Pixels(),0,before.size());
    s.Free(); SnapEqual(held,before);
    Balanced(); puts("PASS logical Unlock detaches held snapshots before subsequent storage writes");
  }
  Balanced(); assert(allocations==releases);
  printf("PASS all; native locks/unlocks=%u/%u, Cairo borrows/releases=%u/%u; SIZE_MAX=%llu\n",
    nativeLocks,nativeUnlocks,bitsLocks,bitsUnlocks,static_cast<unsigned long long>(SIZE_MAX));
}
