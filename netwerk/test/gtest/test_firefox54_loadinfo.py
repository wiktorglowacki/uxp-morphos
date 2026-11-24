#!/usr/bin/env python3
"""Exercise production null-loadInfo boundaries with minimal host adapters.

This checks actual consumer bodies/blocks and error/completion counts. It does
not instantiate XPCOM channels or replace native browser qualification.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


def block(source, start):
    opening = source.index("{", start)
    end, depth = opening + 1, 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[opening:end]


def body(source, name):
    return block(source, source.index(name))


def check(root):
    def read(path):
        return (root / path).read_text()

    xhr = read("dom/xhr/XMLHttpRequestMainThread.cpp")
    intercepted = read("netwerk/protocol/http/InterceptedChannel.cpp")
    replacements = {
        "XHR_CORSSITE": body(xhr, "XMLHttpRequestMainThread::IsCrossSiteCORSRequest("),
        "XHR_ATTRS": body(xhr, "XMLHttpRequestMainThread::SetOriginAttributes("),
        "CHROME_POLICY": body(intercepted, "InterceptedChannelChrome::GetInternalContentPolicyType("),
        "CONTENT_POLICY": body(intercepted, "InterceptedChannelContent::GetInternalContentPolicyType("),
    }
    for label, path in [("SCRIPT", "dom/script/ScriptLoader.cpp"),
                        ("CSS", "layout/style/Loader.cpp")]:
        source = read(path)
        anchor = source.index("if (loadInfo->GetEnforceSRI())")
        start = source.rfind("nsCOMPtr<nsILoadInfo> loadInfo =", 0, anchor)
        replacements[label] = source[start:anchor]
    source = read("dom/workers/ServiceWorkerEvents.cpp")
    anchor = source.index("CSPPermitsResponse(loadInfo))")
    start = source.rfind("if (", 0, anchor)
    replacements["SW_RESPONSE"] = source[start:source.index("{", start)] + block(source, start)
    source = body(read("netwerk/protocol/http/nsCORSListenerProxy.cpp"),
                  "CheckUpgradeInsecureRequestsPreventsCORS(")
    replacements["CORS_UPGRADE"] = source[source.index("nsCOMPtr<nsILoadInfo> loadInfo;"):-1]
    source = body(read("uriloader/prefetch/nsPrefetchService.cpp"), "nsPrefetchNode::OnStartRequest(")
    start = source.index("nsCOMPtr<nsILoadInfo> loadInfo =")
    replacements["PREFETCH"] = source[start:source.index("// no need to prefetch http error page", start)]
    source = body(read("dom/fetch/FetchDriver.cpp"), "FetchDriver::HttpFetch(")
    start = source.index("nsCOMPtr<nsILoadInfo> loadInfo = chan->GetLoadInfo();")
    end = source.index("loadInfo->SetCorsPreflightInfo", start)
    end = source.index(";", end) + 1
    replacements["FETCH"] = source[start:end]
    code = CPP
    for key, value in replacements.items():
        code = code.replace("@" + key + "@", value)
    with tempfile.TemporaryDirectory(prefix="loadinfo-boundaries-") as temp:
        cpp, exe = Path(temp) / "check.cpp", Path(temp) / "check"
        cpp.write_text(code)
        subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=5)


CPP = r'''
#include <cassert>
#include <cstdio>
using nsresult = int;
using nsContentPolicyType = unsigned;
const int NS_OK = 0, NS_ERROR_UNEXPECTED = 9, NS_ERROR_CONTENT_BLOCKED = 10, NS_BINDING_ABORTED = 11;
#define NS_FAILED(rv) ((rv) != NS_OK)
#define NS_ENSURE_SUCCESS(rv,result) do { if (NS_FAILED(rv)) return result; } while (0)
#define NS_ENSURE_STATE(value) do { if (!(value)) return NS_ERROR_UNEXPECTED; } while (0)
#define NS_ENSURE_ARG(value) NS_ENSURE_STATE(value)
#define MOZ_ASSERT(value) ((void)0)
enum class LoadTainting { Basic, CORS, Opaque };
struct OriginAttributesDictionary {};
struct GenericOriginAttributes { explicit GenericOriginAttributes(const OriginAttributesDictionary&) {} };
struct NeckoOriginAttributes { void SetFromGenericAttributes(const GenericOriginAttributes&) {} };
struct nsILoadInfo {
  LoadTainting taint = LoadTainting::Basic;
  unsigned policy = 7;
  bool upgrade = false;
  int attrWrites = 0, preflights = 0;
  LoadTainting GetTainting() const { return taint; }
  unsigned InternalContentPolicyType() const { return policy; }
  bool GetUpgradeInsecureRequests() const { return upgrade; }
  void SetOriginAttributes(const NeckoOriginAttributes&) { ++attrWrites; }
  void SetCorsPreflightInfo(int, bool) { ++preflights; }
};
template<class T> struct nsCOMPtr {
  T* ptr = nullptr;
  nsCOMPtr() {} nsCOMPtr(T* p):ptr(p) {}
  T* operator->() const { return ptr; }
  operator T*() const { return ptr; }
};
template<class T> T** getter_AddRefs(nsCOMPtr<T>& p) { return &p.ptr; }
struct Channel {
  explicit Channel(nsILoadInfo* value):info(value) {}
  nsILoadInfo* info;
  int cancels = 0;
  nsresult status = NS_OK;
  nsILoadInfo* GetLoadInfo() { return info; }
  int GetLoadInfo(nsILoadInfo** out) { *out = info; return NS_OK; }
  int GetStatus(nsresult* out) { *out = status; return NS_OK; }
  void Cancel(int error) { ++cancels; status = error; }
};
struct XHR {
  enum class State { opened };
  State mState = State::opened;
  bool mFlagSend = false;
  Channel* mChannel;
  bool IsCrossSiteCORSRequest() const @XHR_CORSSITE@
  void SetOriginAttributes(const OriginAttributesDictionary& aAttrs) @XHR_ATTRS@
};
struct Intercepted {
  Channel* mChannel;
  int chrome(unsigned* aPolicyType) @CHROME_POLICY@
  int content(unsigned* aPolicyType) @CONTENT_POLICY@
};
struct Loader {
  int completions = 0, error = NS_OK;
  void SheetComplete(void*, int value) { ++completions; error = value; }
};
struct Stylesheet {
  Channel* channel;
  Loader* mLoader;
  int continued = 0;
  int complete() { @CSS@ ++continued; return NS_OK; }
};
int script(Channel* channel) { @SCRIPT@ return NS_OK; }
struct Response {
  Channel* mChannel;
  bool allowed;
  int policyChecks = 0, continued = 0;
  bool CSPPermitsResponse(nsILoadInfo* info) { assert(info); ++policyChecks; return allowed; }
  int run(nsILoadInfo* loadInfo) { @SW_RESPONSE@ ++continued; return NS_OK; }
};
bool upgrade(Channel* aChannel) { int rv; @CORS_UPGRADE@ }
struct Prefetch {
  bool mShouldFireLoadEvent = false;
  int begin(Channel* httpChannel) { int rv; @PREFETCH@ return NS_OK; }
};
int fetch(Channel* chan) { int unsafeHeaders = 0; @FETCH@ return NS_OK; }
int main() {
  nsILoadInfo metadata;
  Channel empty{nullptr}, valid{&metadata};
  XHR xhr; xhr.mChannel = &empty;
  assert(!xhr.IsCrossSiteCORSRequest());
  xhr.SetOriginAttributes({});
  assert(empty.cancels == 1 && empty.status == NS_ERROR_UNEXPECTED);
  xhr.mChannel = &valid; xhr.SetOriginAttributes({});
  assert(metadata.attrWrites == 1 && valid.cancels == 0);
  assert(!xhr.IsCrossSiteCORSRequest()); metadata.taint = LoadTainting::CORS;
  assert(xhr.IsCrossSiteCORSRequest()); metadata.taint = LoadTainting::Basic;
  Intercepted intercepted; unsigned policy = 99;
  intercepted.mChannel = &empty;
  assert(intercepted.chrome(&policy) == NS_ERROR_UNEXPECTED && policy == 99);
  assert(intercepted.content(&policy) == NS_ERROR_UNEXPECTED && policy == 99);
  intercepted.mChannel = &valid;
  assert(intercepted.chrome(&policy) == NS_OK && policy == 7);
  assert(intercepted.content(&policy) == NS_OK && policy == 7);
  Loader loader; Stylesheet sheet; sheet.channel = &empty; sheet.mLoader = &loader;
  assert(sheet.complete() == NS_OK && loader.completions == 1 && loader.error == NS_ERROR_UNEXPECTED && sheet.continued == 0);
  sheet.channel = &valid;
  assert(sheet.complete() == NS_OK && loader.completions == 1 && sheet.continued == 1);
  assert(script(&empty) == NS_ERROR_UNEXPECTED && script(&valid) == NS_OK);
  Response response; response.mChannel = &empty; response.allowed = true;
  int canceled = empty.cancels;
  assert(response.run(nullptr) == NS_OK && empty.cancels == canceled + 1 && response.policyChecks == 0 && response.continued == 0);
  response.mChannel = &valid; response.allowed = false;
  assert(response.run(&metadata) == NS_OK && valid.cancels == 1 && response.continued == 0);
  response.allowed = true;
  assert(response.run(&metadata) == NS_OK && valid.cancels == 1 && response.continued == 1);
  assert(!upgrade(&empty) && !upgrade(&valid)); metadata.upgrade = true;
  assert(upgrade(&valid));
  Prefetch prefetch;
  assert(prefetch.begin(&empty) == NS_BINDING_ABORTED && prefetch.mShouldFireLoadEvent);
  Prefetch normal;
  assert(normal.begin(&valid) == NS_OK && !normal.mShouldFireLoadEvent);
  metadata.taint = LoadTainting::Opaque;
  assert(normal.begin(&valid) == NS_OK && normal.mShouldFireLoadEvent);
  assert(fetch(&empty) == NS_ERROR_UNEXPECTED && metadata.preflights == 0);
  assert(fetch(&valid) == NS_OK && metadata.preflights == 1);
  puts("PASS: production loadInfo boundaries fail closed, preserve normal paths and complete/cancel once");
}
'''


class LoadInfoBoundariesTest(unittest.TestCase):
    def test_real_consumer_boundaries(self):
        check(ROOT)


if __name__ == "__main__":
    unittest.main()
