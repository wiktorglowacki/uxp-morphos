#!/usr/bin/env python3
"""Exercise the actual helper logger factory, including failure and parallel lookup."""
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).resolve().parents[3] / "vm/TraceLogging.cpp"
text = source.read_text()
start = text.index("TraceLoggerThreadState::forThread(const Thread::Id& thread)")
method = "TraceLoggerThread*\n" + text[start:text.index("\n}", start) + 2]
harness = r"""
#include <atomic>
#include <cassert>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#define MOZ_ASSERT(x) assert(x)
namespace Thread { using Id = unsigned; }
static thread_local bool held = false;
struct Mutex {
    std::mutex mutex;
    void lock() { assert(!held); mutex.lock(); held = true; }
    void unlock() { assert(held); held = false; mutex.unlock(); }
};
template<class T> using LockGuard = std::lock_guard<T>;
static int fail = 0;
static std::atomic<unsigned> live{0}, allocations{0}, graphs{0}, enables{0};
struct TraceLoggerThread {
    TraceLoggerThread() { ++live; }
    ~TraceLoggerThread() { --live; }
    bool init() { assert(held); return fail != 2; }
    void initGraph() { assert(held); ++graphs; }
    void enable() { assert(held); ++enables; }
};
template<class T> T* js_new() {
    assert(held); ++allocations; return fail == 1 ? nullptr : new T;
}
template<class T> void js_delete(T* value) { delete value; }
struct ThreadLoggerHashMap {
    std::map<unsigned, TraceLoggerThread*> entries;
    struct AddPtr {
        TraceLoggerThread* logger;
        explicit operator bool() const { return logger != nullptr; }
        AddPtr* operator->() { return this; }
        TraceLoggerThread* value() { return logger; }
    };
    AddPtr lookupForAdd(unsigned id) {
        assert(held); auto it = entries.find(id);
        return {it == entries.end() ? nullptr : it->second};
    }
    bool add(AddPtr&, unsigned id, TraceLoggerThread* logger) {
        assert(held); return fail != 3 && entries.emplace(id, logger).second;
    }
};
struct TraceLoggerThreadState {
    bool initialized = true, offThreadEnabled = false, graphSpewingEnabled = false;
    Mutex lock;
    ThreadLoggerHashMap threadLoggers;
    ~TraceLoggerThreadState() { for (auto entry : threadLoggers.entries) delete entry.second; }
    TraceLoggerThread* forThread(const Thread::Id&);
};
""" + method + r"""
int main() {
    {
        TraceLoggerThreadState state;
        assert(!state.forThread(1));
        assert(!allocations && !live && !graphs && !enables);
        state.offThreadEnabled = true;
        for (fail = 1; fail <= 3; ++fail) {
            assert(!state.forThread(1));
            assert(!live && state.threadLoggers.entries.empty());
        }
        fail = 0;
        auto* first = state.forThread(1);
        assert(first && live == 1 && !graphs && enables == 1);
        assert(state.forThread(1) == first && allocations == 4 && enables == 1);
        state.graphSpewingEnabled = true;
        auto* second = state.forThread(2);
        assert(second && second != first && graphs == 1 && enables == 2);
    }
    assert(!live);
    {
        TraceLoggerThreadState state;
        state.offThreadEnabled = state.graphSpewingEnabled = true;
        std::vector<std::thread> threads;
        TraceLoggerThread* results[8] = {};
        for (unsigned i = 0; i < 8; ++i) threads.emplace_back([&, i] {
            for (unsigned n = 0; n < 1000; ++n) {
                auto* value = state.forThread(i);
                assert(value && (!results[i] || results[i] == value)); results[i] = value;
            }
        });
        for (auto& thread : threads) thread.join();
        assert(live == 8 && state.threadLoggers.entries.size() == 8);
        assert(graphs == 9 && enables == 10 && allocations == 13);
        for (unsigned i = 0; i < 8; ++i)
            for (unsigned j = i + 1; j < 8; ++j) assert(results[i] != results[j]);
    }
    assert(!live);
}
"""
with tempfile.TemporaryDirectory(prefix="powerfox-helper-trace-") as directory:
    cpp, exe = Path(directory) / "check.cpp", Path(directory) / "check"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror", "-pthread",
                    str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("helper trace logger: disabled, allocation/init/map failures, retry, reuse, graph and 8-thread lookup PASS")
