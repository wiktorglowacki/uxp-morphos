#!/usr/bin/env python3
"""Run production feature-query paths with an absent or failing gfx service."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]


def function(path, name):
    source = (root / path).read_text()
    start = source.index(name)
    brace = source.index("{", start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


query = function("gfx/thebes/gfxUtils.cpp", "gfxUtils::ThreadSafeGetFeatureStatus(")
layers = function("dom/canvas/WebGLContext.cpp", "HasAcceleratedLayers(")
angle = function("gfx/gl/GLLibraryEGL.cpp", "IsAccelAngleSupported(")
constants = re.findall(r"const long (FEATURE_\w+) = (\d+);",
                       (root / "widget/nsIGfxInfo.idl").read_text())
harness = r"""
#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
using nsresult = int;
const int NS_OK = 0, NS_ERROR_NOT_AVAILABLE = -1, NS_ERROR_FAILURE = -2;
#define NS_SUCCEEDED(value) ((value) >= 0)
#define NS_FAILED(value) ((value) < 0)
struct nsACString {
  std::string text;
  nsACString(char const* value = "") : text(value) {}
  bool IsEmpty() const { return text.empty(); }
  void AssignLiteral(char const* value) { text = value; }
};
using nsCString = nsACString;
#define NS_LITERAL_CSTRING(value) nsCString(value)
template<typename T> using nsCOMPtr = std::shared_ptr<T>;
template<typename T> struct RefPtr : std::shared_ptr<T> {
  RefPtr(T* value) : std::shared_ptr<T>(value) {}
};
static bool mainThread = true;
static unsigned workerLookups, dispatches;
bool NS_IsMainThread() { return mainThread; }
struct nsIGfxInfo {
""" + "\n".join("static const int %s = %s;" % pair for pair in constants) + r"""
  nsresult result = NS_OK;
  int reported = FEATURE_STATUS_OK, allowed = -1;
  unsigned calls = 0;
  nsresult GetFeatureStatus(int feature, nsACString&, int32_t* status) {
    ++calls;
    if (NS_SUCCEEDED(result)) *status = feature == allowed ? FEATURE_STATUS_OK : reported;
    return result;
  }
};
struct ErrorResult {
  bool Failed() const { return false; }
  nsresult StealNSResult() { return NS_ERROR_FAILURE; }
};
namespace dom { namespace workers {
struct WorkerPrivate {};
enum { Terminating };
WorkerPrivate* GetCurrentThreadWorkerPrivate() {
  static WorkerPrivate worker;
  ++workerLookups;
  return &worker;
}
} }
struct GetFeatureStatusRunnable {
  nsCOMPtr<nsIGfxInfo> info;
  int feature;
  nsACString& failure;
  int32_t* status;
  nsresult result;
  GetFeatureStatusRunnable(dom::workers::WorkerPrivate*,
    nsCOMPtr<nsIGfxInfo> const& i, int f, nsACString& id, int32_t* s)
    : info(i), feature(f), failure(id), status(s), result(NS_OK) {}
  void Dispatch(int, ErrorResult&) {
    ++dispatches;
    result = info->GetFeatureStatus(feature, failure, status);
  }
  nsresult GetNSResult() const { return result; }
};
struct gfxUtils {
  static nsresult ThreadSafeGetFeatureStatus(nsCOMPtr<nsIGfxInfo> const&,
    int32_t, nsACString&, int32_t*);
};
nsresult
""" + query + "\nbool\n" + layers + "\nbool\n" + angle + r"""
int main() {
  nsCOMPtr<nsIGfxInfo> missing;
  nsCString failure;
  for (bool main : {true, false}) {
    mainThread = main;
    int32_t status = 99;
    assert(gfxUtils::ThreadSafeGetFeatureStatus(missing, 8, failure, &status) ==
           NS_ERROR_NOT_AVAILABLE);
    assert(status == 99 && !workerLookups && !dispatches);
    assert(!HasAcceleratedLayers(missing));
    assert(!IsAccelAngleSupported(missing, &failure));
  }
  auto info = std::make_shared<nsIGfxInfo>();
  for (bool main : {true, false}) {
    mainThread = main;
    info->result = NS_ERROR_FAILURE;
    assert(!HasAcceleratedLayers(info));
    assert(!IsAccelAngleSupported(info, &failure));
    info->result = NS_OK;
    info->reported = nsIGfxInfo::FEATURE_BLOCKED_DEVICE;
    assert(!HasAcceleratedLayers(info));
    assert(!IsAccelAngleSupported(info, &failure));
    info->allowed = nsIGfxInfo::FEATURE_OPENGL_LAYERS;
    assert(HasAcceleratedLayers(info));
    info->allowed = nsIGfxInfo::FEATURE_WEBGL_ANGLE;
    assert(IsAccelAngleSupported(info, &failure));
    info->allowed = -1;
  }
  assert(workerLookups && dispatches);
}
"""
with tempfile.TemporaryDirectory(prefix="gfxinfo-failure-") as directory:
    cpp = Path(directory) / "check.cpp"
    binary = Path(directory) / "check"
    cpp.write_text(harness)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++11", "-Wall",
                    "-Wextra", "-Werror", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("GfxInfo checks passed: absent/failed services reject safely; blocked/OK statuses and worker dispatch preserved")
