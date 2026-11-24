#!/usr/bin/env python3
"""Exercise actual Ogg cleanup methods with real libogg allocation failures.

Only nsDeque/nsTArray storage adapters and Mozilla diagnostic macros are
replaced. Packet destruction, queue ownership operations, Reset, base header
decode and the destructor come from the selected production source. Native
codec/parser coverage remains a separate registered gtest qualification.
"""
import argparse
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path)
    parser.add_argument('--header', type=Path)
    parser.add_argument('--sanitize', action='store_true')
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--cxx', default='c++')
    args = parser.parse_args()
    source = (args.source or ROOT / 'dom/media/ogg/OggCodecState.cpp').read_text()
    header = (args.header or ROOT / 'dom/media/ogg/OggCodecState.h').read_text()
    extract = runpy.run_path(str(ROOT / 'dom/media/gtest/test_firefox54_decoder_lifecycle.py'))['function']
    methods = '\n'.join(extract(source, name) for name in [
        'OggCodecState::~OggCodecState()', 'OggCodecState::Reset()',
        'OggCodecState::ClearUnstamped()', '\nOggCodecState::ReleasePacket(',
        'OggPacketQueue::Append('])
    deallocator = extract(header, 'class OggPacketDeallocator :', inline=True) + ';\n'
    queue = extract(header, 'class OggPacketQueue :', inline=True) + ';\n'
    decode = extract(header, 'virtual bool DecodeHeader(', inline=True)
    code = r'''
#include <ogg/ogg.h>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>
#ifdef HARNESS_SANITIZED
#include <sanitizer/asan_interface.h>
#endif
#define MOZ_COUNT_DTOR(type)
#define NS_ASSERTION(condition, message) assert(condition)
using nsresult = int;
constexpr nsresult NS_OK = 0, NS_ERROR_FAILURE = -1;
static void check(bool value, const char* message) {
  if (!value) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
class nsDequeFunctor {
public:
  virtual ~nsDequeFunctor() {}
  virtual void* operator()(void*) = 0;
};
class nsDeque {
  std::deque<void*> entries;
  nsDequeFunctor* destroy;
public:
  explicit nsDeque(nsDequeFunctor* fn) : destroy(fn) {}
  ~nsDeque() { check(entries.empty(), "owning queue drained"); delete destroy; }
  size_t GetSize() const { return entries.size(); }
  void Push(void* p) { entries.push_back(p); }
  void PushFront(void* p) { entries.push_front(p); }
  void* PeekFront() { return entries.empty() ? nullptr : entries.front(); }
  void* PopFront() { void* p = PeekFront(); if (p) entries.pop_front(); return p; }
  void* Pop() {
    if (entries.empty()) return nullptr;
    void* p = entries.back(); entries.pop_back(); return p;
  }
  void Erase() { while (!entries.empty()) (*destroy)(PopFront()); }
};
DEALLOCATOR
QUEUE
template<typename T> struct PacketArray : std::vector<T> {
  uint32_t Length() const { return this->size(); }
  void Clear() { this->clear(); }
};
class OggCodecState {
public:
  ogg_stream_state mState = {};
  OggPacketQueue mPackets;
  PacketArray<ogg_packet*> mUnstamped;
  bool mDoneReadingHeaders = false;
  OggCodecState() { check(ogg_stream_init(&mState, 0) == 0, "stream init"); }
  ~OggCodecState();
  nsresult Reset();
  void ClearUnstamped();
  static void ReleasePacket(ogg_packet*);
  DECODE
};
METHODS
struct Allocation { const void* packet; const void* data; };
static std::vector<Allocation> allocations;
static ogg_packet* packet() {
  ogg_packet* p = new ogg_packet();
  p->bytes = 32; p->packet = new unsigned char[32]();
  allocations.push_back({p, p->packet}); return p;
}
static void freed() {
#ifdef HARNESS_SANITIZED
  for (const auto& allocation : allocations) {
    check(__asan_address_is_poisoned(allocation.packet), "packet object was released");
    check(__asan_address_is_poisoned(allocation.data), "packet payload was released");
  }
#endif
  allocations.clear();
}
struct Page {
  std::vector<unsigned char> header, body;
  ogg_page view;
  Page(size_t bytes, uint32_t sequence, size_t segments = 0)
    : header(27 + (segments ? segments : bytes / 255 + 1)), body(bytes) {
    std::memcpy(header.data(), "OggS", 4);
    header[5] = sequence ? 0 : 2;
    for (int i = 0; i < 4; ++i) header[18+i] = sequence >> (8*i);
    header[26] = header.size() - 27;
    for (size_t i = 27, left = bytes; i < header.size(); ++i) {
      header[i] = std::min<size_t>(255, left); left -= header[i];
    }
    view = {header.data(), static_cast<long>(header.size()), body.data(), static_cast<long>(body.size())};
  }
};
static void buffer(OggCodecState& state) {
  state.mUnstamped.push_back(packet()); state.mUnstamped.push_back(packet());
  state.mPackets.Append(packet()); state.mPackets.Append(packet());
}
static void drained(OggCodecState& state) {
  check(state.mUnstamped.empty(), "unstamped packets drained even when libogg reset fails");
  check(state.mPackets.IsEmpty(), "queued packets drained even when libogg reset fails");
  freed();
}
static unsigned failures = 0;
static void* fail_realloc(void*, size_t) { ++failures; return nullptr; }
static void reset_failure(bool lacing) {
  OggCodecState state;
  buffer(state);
  if (lacing) {
    for (uint32_t i = 0; i < 4; ++i) {
      Page page(0, i, 255);
      check(ogg_stream_pagein(&state.mState, &page.view) == 0, "fill lacing table");
    }
  }
  Page page(lacing ? 0 : 20000, lacing ? 4 : 0, lacing ? 255 : 0);
  ogg_set_mem_functions(std::malloc, std::calloc, fail_realloc, std::free);
  int result = ogg_stream_pagein(&state.mState, &page.view);
  ogg_set_mem_functions(std::malloc, std::calloc, std::realloc, std::free);
  check(result == -1 && ogg_stream_check(&state.mState) == -1, "allocation failure invalidates actual libogg state");
  check(state.Reset() == NS_ERROR_FAILURE, "reset preserves library failure");
  drained(state);
  check(state.Reset() == NS_ERROR_FAILURE, "repeated failed reset remains safe");
  drained(state);
}
int main() {
  {
    OggCodecState state;
    buffer(state);
    check(state.Reset() == NS_OK, "normal reset succeeds"); drained(state);
    check(state.Reset() == NS_OK, "repeated successful reset");
  }
  reset_failure(false); reset_failure(true);
  check(failures == 2, "both body and lacing real realloc failures exercised");
  {
    OggCodecState state;
    buffer(state); ogg_stream_clear(&state.mState);
    // The actual destructor must also release clones after library failure.
  }
  freed();
  {
    OggCodecState state;
    check(state.DecodeHeader(packet()), "base header decode succeeds and consumes ownership");
    check(state.mDoneReadingHeaders, "base header decode marks completion");
    check(state.DecodeHeader(nullptr), "null packet cleanup is harmless");
  }
  freed();
  {
    OggPacketQueue queue;
    ogg_packet* first = packet();
    queue.Append(first); queue.Append(packet());
    check(queue.PeekFront() == first, "peek borrows packet");
    OggCodecState::ReleasePacket(queue.PopFront());
    queue.PushFront(queue.Pop());
    OggCodecState::ReleasePacket(queue.PopFront());
    check(queue.IsEmpty(), "explicit packet transfers leave no duplicate owner");
  }
  freed();
  std::puts("PASS: real libogg body/lacing realloc failures, successful/repeated resets, destructor cleanup, base header ownership and queue transfers");
}
'''
    for name, value in [('DEALLOCATOR', deallocator), ('QUEUE', queue),
                        ('DECODE', decode), ('METHODS', methods)]:
        code = code.replace(name, value)
    with tempfile.TemporaryDirectory(prefix='bluefox54-ogg-ownership-') as directory:
        work = Path(directory)
        (work / 'probe.cpp').write_text(code)
        (work / 'plmemsearch.h').write_text('#include <string.h>\n#define PL_MEMCHR memchr\n')
        flags = ['-g', '-O1', '-fno-omit-frame-pointer']
        if args.sanitize:
            flags += ['-fsanitize=address,undefined', '-DHARNESS_SANITIZED']
        include = ['-I' + str(work), '-I' + str(ROOT / 'media/libogg/include')]
        objects = []
        for name in ['ogg_framing', 'ogg_alloc']:
            obj = str(work / (name + '.o'))
            subprocess.run([args.cc] + flags + include + ['-c', str(ROOT / 'media/libogg/src' / (name + '.c')), '-o', obj], check=True)
            objects.append(obj)
        subprocess.run([args.cxx, '-std=c++11', '-DDEBUG'] + flags + include + [str(work / 'probe.cpp')] + objects + ['-o', str(work / 'probe')], check=True)
        subprocess.run([str(work / 'probe')], check=True, timeout=15)


if __name__ == '__main__':
    main()
