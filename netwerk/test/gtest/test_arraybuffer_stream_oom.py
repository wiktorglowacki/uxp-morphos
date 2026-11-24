#!/usr/bin/env python3
"""Run the actual SetData body with a failing allocator and host JS-value adapters.

This checks error/state handling, not native JSAPI or real system exhaustion.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "netwerk/base/ArrayBufferInputStream.cpp"


def check(source):
    start = source.index("{", source.index("ArrayBufferInputStream::SetData("))
    end, depth = start + 1, 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    with tempfile.TemporaryDirectory(prefix="arraybuffer-oom-") as temp:
        cpp, exe = Path(temp) / "check.cpp", Path(temp) / "check"
        cpp.write_text(CPP.replace("@BODY@", source[start:end]))
        subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror",
                        str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


CPP = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>
using nsresult = int;
#define NS_OK 0
#define NS_ERROR_FAILURE 1
#define NS_ERROR_OUT_OF_MEMORY 2
struct JSContext {};
struct JSObject { std::vector<char> data{'a','b','c','d'}; bool valid = true; };
namespace JS {
struct Value {
  JSObject* p;
  bool isObject() const { return p; }
  JSObject& toObject() const { return *p; }
};
template<class T> using Handle = const T&;
struct RootedObject {
  JSObject* p;
  RootedObject(JSContext*, JSObject* v) : p(v) {}
  operator JSObject*() { return p; }
};
struct AutoCheckCannotGC {};
}
bool JS_IsArrayBufferObject(JSObject* p) { return p->valid; }
uint32_t JS_GetArrayBufferByteLength(JSObject* p) { return p->data.size(); }
void* JS_GetArrayBufferData(JSObject* p, bool* shared, JS::AutoCheckCannotGC&) { *shared = false; return p->data.data(); }
static bool failAllocation;
namespace mozilla {
template<class T> std::unique_ptr<T> MakeUnique(size_t size) {
  if (failAllocation) throw std::bad_alloc();
  return std::unique_ptr<T>(new typename std::remove_extent<T>::type[size]());
}
template<class T> std::unique_ptr<T> MakeUniqueFallible(size_t size) {
  if (failAllocation) return nullptr;
  return MakeUnique<T>(size);
}
template<class T> T&& Move(T& p) { return std::move(p); }
}
struct ArrayBufferInputStream {
  std::unique_ptr<char[]> mArrayBuffer;
  uint32_t mBufferLength = 0, mPos = 0;
  nsresult SetData(JS::Handle<JS::Value>, uint32_t, uint32_t, JSContext*);
};
nsresult ArrayBufferInputStream::SetData(JS::Handle<JS::Value> aBuffer, uint32_t aByteOffset, uint32_t aLength, JSContext* aCx) @BODY@
int main() {
  JSObject object;
  JS::Value value{&object};
  JSContext cx;
  ArrayBufferInputStream stream;
  failAllocation = true;
  assert(stream.SetData(value, 0, 4, &cx) == NS_ERROR_OUT_OF_MEMORY);
  assert(!stream.mArrayBuffer && stream.mBufferLength == 0 && stream.mPos == 0);
  failAllocation = false;
  assert(stream.SetData(value, 1, UINT32_MAX, &cx) == NS_OK);
  assert(stream.mBufferLength == 3 && std::memcmp(stream.mArrayBuffer.get(), "bcd", 3) == 0);
  stream.mPos = 1;
  char* old = stream.mArrayBuffer.get();
  failAllocation = true;
  assert(stream.SetData(value, 0, 1, &cx) == NS_ERROR_OUT_OF_MEMORY);
  assert(stream.mArrayBuffer.get() == old && stream.mBufferLength == 3 && stream.mPos == 1);
  assert(std::memcmp(old, "bcd", 3) == 0);
  failAllocation = false;
  ArrayBufferInputStream empty;
  assert(empty.SetData(value, UINT32_MAX, UINT32_MAX, &cx) == NS_OK);
  assert(empty.mBufferLength == 0);
  puts("PASS: real ArrayBuffer SetData returns OOM and preserves prior bytes/length/position on failure");
}
"""


class ArrayBufferStreamOOMTest(unittest.TestCase):
    def test_allocation_failure_and_prior_state(self):
        check(SOURCE.read_text())


if __name__ == "__main__":
    unittest.main()
