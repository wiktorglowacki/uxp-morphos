#!/usr/bin/env python3
"""Exercise actual graph shutdown methods with counted stream/reference owners.

Optional GraphDriver.cpp and MediaStreamGraph.cpp paths support old controls.
Native AudioContext suspend/resume/close and process return remain VM checks.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[4]
driver = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "dom/media/GraphDriver.cpp"
graph = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "dom/media/MediaStreamGraph.cpp"
assert "const RefPtr<MediaStreamGraphImpl> mGraphImpl;" in (
    root / "dom/media/GraphDriver.h").read_text(), "Update the test's driver ownership model"
assert "RefPtr<GraphDriver> mDriver;" in (
    root / "dom/media/MediaStreamGraphImpl.h").read_text(), "Update the test's graph ownership model"


def method(text, signature):
    start = text.index(signature)
    return text[start:text.index("\n}\n", start) + 3]


driver_text = driver.read_text()
methods = method(driver_text, "NS_IMETHODIMP\nAsyncCubebTask::Run()")
methods += method(driver_text, "void\nAudioCallbackDriver::Stop()")
methods += method(driver_text, "void\nAudioCallbackDriver::Destroy()")
methods += method(graph.read_text(), "void\nMediaStreamGraphImpl::Destroy()")

harness = r"""
#include <cassert>
#include <cstdio>
#include <memory>
#include <thread>
#define MOZ_ASSERT(c) assert(c)
#define MOZ_CRASH(message) assert(false)
#define NS_WARNING(message) do {} while (0)
#define STREAM_LOG(...) do {} while (0)
#define LIFECYCLE_LOG(...) do {} while (0)
#define NS_IMETHODIMP int
#define NS_OK 0
#define CUBEB_OK 0
template<class T> using RefPtr = std::shared_ptr<T>;
enum class AsyncCubebOperation { INIT, SHUTDOWN };
struct GraphDriver;
static int graphs, drivers, streams, stops, closes, reports;
static const auto mainThread = std::this_thread::get_id();
struct MediaStreamGraphImpl {
  RefPtr<GraphDriver> mDriver;
  RefPtr<MediaStreamGraphImpl> mSelfRef;
  MediaStreamGraphImpl() { ++graphs; }
  ~MediaStreamGraphImpl() { --graphs; }
  void Destroy();
};
void UnregisterWeakMemoryReporter(MediaStreamGraphImpl*) { ++reports; }
struct GraphDriver {
  const RefPtr<MediaStreamGraphImpl> mGraphImpl;
  explicit GraphDriver(const RefPtr<MediaStreamGraphImpl>& graph)
    : mGraphImpl(graph) { ++drivers; }
  virtual ~GraphDriver() { --drivers; }
};
struct NativeStream {
  bool running = true;
  NativeStream() { ++streams; }
  ~NativeStream() { --streams; }
};
int cubeb_stream_stop(NativeStream* stream) {
  assert(std::this_thread::get_id() != mainThread);
  if (!stream) return -1; // same null-stream behavior as cubeb.c
  stream->running = false;
  ++stops;
  return CUBEB_OK;
}
void cubeb_stream_destroy(NativeStream* stream) {
  if (!stream) return;
  assert(std::this_thread::get_id() != mainThread && !stream->running);
  ++closes;
  delete stream;
}
struct StreamOwner {
  NativeStream* stream = nullptr;
  ~StreamOwner() { reset(); }
  operator NativeStream*() const { return stream; }
  void reset(NativeStream* next = nullptr) {
    cubeb_stream_destroy(stream);
    stream = next;
  }
};
struct AudioCallbackDriver : GraphDriver {
  StreamOwner mAudioStream;
  void* mAudioInput = nullptr;
  explicit AudioCallbackDriver(const RefPtr<MediaStreamGraphImpl>& graph)
    : GraphDriver(graph) {}
  void Init() {
    assert(!mAudioStream.stream);
    mAudioStream.reset(new NativeStream);
  }
  void Stop();
  void Destroy();
  void CompleteAudioContextOperations(AsyncCubebOperation operation) {
    assert(operation == AsyncCubebOperation::INIT ?
           mAudioStream.stream != nullptr : mAudioStream.stream == nullptr);
  }
};
struct AsyncCubebTask {
  RefPtr<AudioCallbackDriver> mDriver;
  AsyncCubebOperation mOperation;
  RefPtr<MediaStreamGraphImpl> mShutdownGrip;
  AsyncCubebTask(const RefPtr<AudioCallbackDriver>& driver,
                AsyncCubebOperation operation)
    : mDriver(driver), mOperation(operation), mShutdownGrip(driver->mGraphImpl) {}
  int Run();
};
"""

checks = r"""
static void run(const RefPtr<AudioCallbackDriver>& driver,
                AsyncCubebOperation operation) {
  AsyncCubebTask task(driver, operation);
  std::thread worker([&] { assert(task.Run() == NS_OK); });
  worker.join();
  if (operation == AsyncCubebOperation::SHUTDOWN)
    assert(!task.mDriver && !task.mShutdownGrip);
}
static void finalShutdown(bool retainDriver) {
  auto graph = std::make_shared<MediaStreamGraphImpl>();
  graph->mSelfRef = graph;
  auto driver = std::make_shared<AudioCallbackDriver>(graph);
  graph->mDriver = driver;
  run(driver, AsyncCubebOperation::INIT);
  run(driver, AsyncCubebOperation::SHUTDOWN);
  assert(streams == 0 && !driver->mAudioStream.stream);
  std::weak_ptr<MediaStreamGraphImpl> weakGraph = graph;
  std::weak_ptr<GraphDriver> weakDriver = driver;
  if (retainDriver) {
    graph->Destroy();
    assert(!graph->mDriver && !graph->mSelfRef);
    graph.reset();
    assert(!weakGraph.expired()); // deferred driver still protects its graph
    driver.reset();
  } else {
    auto* raw = graph.get();
    driver.reset();
    graph.reset(); // leave only the graph/driver/self ownership cycle
    raw->Destroy(); // local driver must keep graph alive through this call
  }
  assert(weakGraph.expired() && weakDriver.expired());
  assert(graphs == 0 && drivers == 0);
}
static void retiredDriver() {
  auto graph = std::make_shared<MediaStreamGraphImpl>();
  graph->mSelfRef = graph;
  auto retired = std::make_shared<AudioCallbackDriver>(graph);
  auto resumed = std::make_shared<AudioCallbackDriver>(graph);
  graph->mDriver = resumed;
  run(retired, AsyncCubebOperation::SHUTDOWN); // failed initialization owns no stream
  run(retired, AsyncCubebOperation::INIT);
  run(resumed, AsyncCubebOperation::INIT);
  run(retired, AsyncCubebOperation::SHUTDOWN);
  assert(streams == 1 && !retired->mAudioStream.stream);
  assert(resumed->mAudioStream.stream->running); // retirement cannot stop successor
  run(resumed, AsyncCubebOperation::SHUTDOWN);
  graph->Destroy();
  graph.reset();
  retired.reset();
  resumed.reset();
  assert(graphs == 0 && drivers == 0 && streams == 0);
}
int main() {
  finalShutdown(true);
  finalShutdown(false);
  retiredDriver();
  assert(stops == 4 && closes == 4 && reports == 3);
  std::puts("PASS graph shutdown: worker closes, retired driver, cycle release, deferred lifetime");
}
"""

with tempfile.TemporaryDirectory(prefix="graph-shutdown-") as directory:
    cpp, binary = Path(directory) / "test.cpp", Path(directory) / "test"
    cpp.write_text(harness + methods + checks)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++14", "-Wall", "-Wextra",
                    "-Werror", "-pthread", str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
