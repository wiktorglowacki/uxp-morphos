#!/usr/bin/env python3
"""Execute the real GetAsSourceSurface body with observable ownership doubles."""
from pathlib import Path
import os
import subprocess
import tempfile

source = Path(__file__).resolve().parents[1] / 'SharedRGBImage.cpp'
text = source.read_text()
start = text.find('static void\nReleaseTextureClient')
if start < 0:
    start = text.index('already_AddRefed<gfx::SourceSurface>\nSharedRGBImage::GetAsSourceSurface()')
body = text[start:text.index('\n} // namespace layers', start)]

support = r'''
#include <cassert>
#include <memory>
#define NS_ASSERTION(c, msg) assert(c)
#define NS_IsMainThread() true
#define ADDREF_MANUALLY(p) (p)->AddRef()
#define RELEASE_MANUALLY(p) (p)->Release()
template<class T> using already_AddRefed = std::shared_ptr<T>;
template<class T> struct RefPtr : std::shared_ptr<T> {
  using std::shared_ptr<T>::shared_ptr;
  RefPtr() = default;
  RefPtr(std::shared_ptr<T> p) : std::shared_ptr<T>(p) {}
  std::shared_ptr<T> forget() { auto p = *this; this->reset(); return p; }
};
namespace mozilla {
namespace gfx {
struct UserDataKey {};
struct SourceSurface {
  UserDataKey* key = nullptr;
  void* data = nullptr;
  void (*release)(void*) = nullptr;
  void* GetUserData(UserDataKey* k) { return key == k ? data : nullptr; }
  void AddUserData(UserDataKey* k, void* d, void (*r)(void*)) {
    assert(!data); key = k; data = d; release = r;
  }
  ~SourceSurface() { if (release) release(data); }
};
struct DrawTarget {
  bool failSnapshot = false;
  std::weak_ptr<SourceSurface> snapshot;
  RefPtr<SourceSurface> Snapshot() {
    if (failSnapshot) return nullptr;
    auto s = snapshot.lock();
    if (!s) { s = std::make_shared<SourceSurface>(); snapshot = s; }
    return s;
  }
};
}
namespace layers {
struct BufferTextureData {
  RefPtr<gfx::DrawTarget> target = std::make_shared<gfx::DrawTarget>();
  RefPtr<gfx::DrawTarget> BorrowDrawTarget() { return target; }
  BufferTextureData* AsBufferTextureData() { return this; }
};
struct TextureClient {
  int refs = 1;
  bool* destroyed;
  BufferTextureData buffer;
  explicit TextureClient(bool* flag) : destroyed(flag) {}
  void AddRef() { ++refs; }
  void Release() { if (!--refs) { *destroyed = true; delete this; } }
  BufferTextureData* GetInternalData() { return &buffer; }
};
struct SharedRGBImage {
  TextureClient* mTextureClient;
  RefPtr<gfx::SourceSurface> mSourceSurface;
  already_AddRefed<gfx::SourceSurface> GetAsSourceSurface();
};
'''
tests = r'''
}
}
int main() {
  using namespace mozilla::layers;
  bool destroyed = false;
  auto texture = new TextureClient(&destroyed);
  SharedRGBImage image{texture, {}};
  auto surface = image.GetAsSourceSurface();
  assert(surface && texture->refs == 2);
  assert(image.GetAsSourceSurface() == surface && texture->refs == 2);
  image.mSourceSurface.reset();
  assert(image.GetAsSourceSurface() == surface && texture->refs == 2);
  image.mSourceSurface.reset();
  texture->Release();
  assert(!destroyed);
  surface.reset();
  assert(destroyed);

  destroyed = false;
  texture = new TextureClient(&destroyed);
  SharedRGBImage failure{texture, {}};
  texture->buffer.target->failSnapshot = true;
  assert(!failure.GetAsSourceSurface() && texture->refs == 1);
  texture->buffer.target.reset();
  assert(!failure.GetAsSourceSurface() && texture->refs == 1);
  texture->Release();
  assert(destroyed);
}
'''
with tempfile.TemporaryDirectory(prefix='shared-rgb-lifetime-') as temp:
    cpp = Path(temp) / 'check.cpp'
    exe = Path(temp) / 'check'
    cpp.write_text(support + body + tests)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++14', '-Wall', '-Wextra',
                    '-Werror', '-g', '-O1',
                    str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: surface owns texture once, cached snapshots do not leak, null targets/snapshots retain no extra reference')
