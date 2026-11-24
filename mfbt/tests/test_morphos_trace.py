#!/usr/bin/env python3
"""Check actual MorphOS tracers at startup, saturation and concurrent append."""
from pathlib import Path
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1] / 'MorphOSCompat.c'
body = source.read_text()
def extract(body, name):
    start = body.index('void\n' + name + '(const char* fmt, ...)')
    return body[start:body.index('\n}\n', start) + 3]

prefix = r'''
#include <atomic>
#include <cassert>
#include <climits>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <thread>
#include <vector>
#include <sys/resource.h>
std::atomic<unsigned> formats{0}, lengths{0};
int observed_vsnprintf(char* buf, size_t capacity, const char* format, va_list args) {
    ++formats;
    return vsnprintf(buf, capacity, format, args);
}
size_t observed_strlen(const char* value) { ++lengths; return strlen(value); }
volatile char gMorphOSTrace[262144], gMorphOSInputTrace[524288];
static volatile int32_t sMorphOSTraceOffset, sMorphOSInputTraceOffset;
static volatile int32_t sMorphOSTraceStarted, sMorphOSInputTraceStarted;
#define vsnprintf observed_vsnprintf
#define strlen observed_strlen
'''
main = r'''
typedef void (*Tracer)(const char*, ...);
void check(Tracer trace, volatile char* buffer, size_t size,
           volatile int32_t& offset, volatile int32_t& started, const char* marker) {
    // Initial zero must still initialize the ordinary marker and first record.
    assert(offset == 0 && started == 0);
    unsigned before = formats.load();
    trace("first:%d", 7);
    assert(formats == before + 1 && started == 1);
    assert(!strncmp((const char*)buffer, marker, std::strlen(marker)));
    assert(strstr((const char*)buffer, "first:7|"));

    // The last single-byte reservation still fits an empty message+NUL.
    offset = int32_t(size - 2);
    trace("");
    assert(offset == int32_t(size - 1));
    assert(buffer[size - 2] == '|' && buffer[size - 1] == 0);
    for (int32_t saturated : {int32_t(size - 1), int32_t(size), int32_t(size + 255),
                              INT32_MAX - 1, INT32_MAX, INT32_MIN, -1}) {
        offset = saturated;
        unsigned f = formats.load(), n = lengths.load();
        char saved = buffer[0];
        for (unsigned i = 0; i < 100; ++i) trace("drop:%d", int(i));
        assert(formats == f && lengths == n);
        assert(offset == saturated && buffer[0] == saved);
    }

    // A formatted message that does not fit is still rejected after its
    // reservation. The next call must stop before formatting/incrementing.
    offset = int32_t(size - 2);
    trace("not enough space");
    assert(offset > int32_t(size));
    before = formats.load();
    int32_t full = offset;
    trace("discarded");
    assert(formats == before && offset == full);

    // Initialize first, then exercise concurrent reservations and terminal
    // saturation. Existing range checks remain responsible for racing calls.
    offset = int32_t(std::strlen(marker));
    std::vector<std::thread> threads;
    for (unsigned thread = 0; thread < 8; ++thread) {
        threads.emplace_back([=]() {
            for (unsigned i = 0; i < 4000; ++i)
                trace("thread=%u entry=%u padding=%0200u", thread, i, i);
        });
    }
    for (auto& thread : threads) thread.join();
    assert(offset >= int32_t(size - 1));
    assert(offset < int32_t(size + 8 * 256));
    before = formats.load();
    full = offset;
    std::vector<char> saved((const char*)buffer, (const char*)buffer + size);
    for (unsigned i = 0; i < 10000; ++i) trace("after full %u", i);
    assert(formats == before && offset == full);
    assert(!memcmp(saved.data(), (const char*)buffer, size));
}
int main() {
    struct rlimit limit = {0, 0};
    setrlimit(RLIMIT_CORE, &limit);
    check(MorphOSTrace, gMorphOSTrace, sizeof(gMorphOSTrace),
          sMorphOSTraceOffset, sMorphOSTraceStarted, "MOSTRACE:");
    check(MorphOSInputTrace, gMorphOSInputTrace, sizeof(gMorphOSInputTrace),
          sMorphOSInputTraceOffset, sMorphOSInputTraceStarted, "INPUTTRACE:");
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    cpp, exe = path / 'trace.cpp', path / 'trace'
    cpp.write_text(prefix + extract(body, 'MorphOSTrace') + extract(body, 'MorphOSInputTrace') + '\n#undef strlen\n' + main)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror', '-pthread', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS: startup, tail, saturation, near-wrap guards, no post-full work and concurrent bounds')
