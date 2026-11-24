#!/usr/bin/env python3
"""Exercise actual MorphOS mapping ownership and the actual GC aligned entry."""
from pathlib import Path
import subprocess
import re
import tempfile

ROOT = Path(__file__).resolve().parents[2]
compat = (ROOT / 'mfbt/MorphOSCompat.c').read_text()
registration = re.search(
    r'MorphOSCdtMappingsExit\[2\]\s*=\s*\{\s*\(void\*\)(\w+),\s*'
    r'\(void\*\)\(intptr_t\)(-?\d+)\s*\}', compat)
assert registration and registration.groups() == ('MorphOSReleaseRemainingMappings', '-78')
start = compat.index('#define MORPHOS_MMAP_SLOTS')
mapping = compat[start:compat.index('/*\n * mprotect()', start)]
mapping = mapping.replace('\nmmap(', '\ntest_mmap(').replace('\nmunmap(', '\ntest_munmap(')
gc = (ROOT / 'js/src/gc/Memory.cpp').read_text()
start = gc.rindex('void*\nMapAlignedPages(')
gc_entry = gc[start:gc.index('\n}\n', start) + 3]

prelude = r'''
#define _DEFAULT_SOURCE
#define XP_MORPHOS 1
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>
#define MOZ_ASSERT(condition) assert(condition)
#define MOZ_ASSERT_IF(condition, result) assert(!(condition) || (result))
#define MORPHOS_PAGE_SIZE 4096
#define MEMF_ANY 0u
#define MEMF_CLEAR 1u
using ULONG = uint32_t;
static size_t pageSize = MORPHOS_PAGE_SIZE;
static size_t allocGranularity = MORPHOS_PAGE_SIZE;
struct NativeAllocation { void* raw; size_t length; bool live; };
static NativeAllocation allocations[8192];
static unsigned allocationCount, frees, nativeCalls;
static size_t liveBytes, lastLength, lastAlignment;
static ULONG lastFlags;
static bool failAllocation;
static void* nativeAllocate(ULONG length, ULONG flags, ULONG alignment) {
    ++nativeCalls;
    lastLength = length; lastAlignment = alignment; lastFlags = flags;
    assert(flags == (MEMF_ANY | MEMF_CLEAR));
    if (failAllocation || length > 16 * 1024 * 1024) {
        errno = EIO; // The public shim must supply its own allocation errno.
        return nullptr;
    }
    size_t physical = length;
    void* result = nullptr;
    if (alignment) {
        physical = (physical + alignment - 1) & ~(size_t(alignment) - 1);
        assert(!posix_memalign(&result, alignment, physical));
        memset(result, 0, physical);
    } else {
        result = calloc(1, physical);
        assert(result);
    }
    assert(allocationCount < 8192);
    allocations[allocationCount++] = {result, physical, true};
    liveBytes += physical;
    return result;
}
static void* AllocVec(ULONG length, ULONG flags) {
    return nativeAllocate(length, flags, 0);
}
static void MorphOSTraceFile(const char*, const char*, ...) {}
extern "C" void MorphOSAllocTraceNote(void*, size_t) {}
extern "C" void MorphOSAllocTraceForget(void*) {}
static void* MorphOSNativeAllocVecAligned(ULONG length, ULONG flags, ULONG alignment) {
    return nativeAllocate(length, flags, alignment);
}
static void FreeVec(void* raw) {
    for (unsigned i = 0; i < allocationCount; ++i) {
        if (allocations[i].raw == raw && allocations[i].live) {
            allocations[i].live = false;
            liveBytes -= allocations[i].length;
            ++frees;
            free(raw);
            return;
        }
    }
    assert(false && "FreeVec must receive the exact live native pointer once");
}
'''
main = r'''
static void zeroes(const char* p, size_t length) {
    for (size_t i = 0; i < length; ++i) assert(p[i] == 0);
}
static void invalid(size_t length, size_t alignment) {
    unsigned before = nativeCalls;
    errno = 0;
    assert(MorphOSMapAlignedMemory(length, alignment) == MAP_FAILED);
    assert(errno == EINVAL && nativeCalls == before);
}
int main() {
    invalid(0, 4096);
    for (size_t alignment : {size_t(0), size_t(1), size_t(4095), size_t(4097), size_t(6000)})
        invalid(4096, alignment);
    invalid(4096, size_t(UINT32_MAX) + 1);
    invalid(UINT32_MAX, 4096);
    invalid(size_t(UINT32_MAX) - 4094, 4096);
    failAllocation = true;
    assert(MorphOSMapAlignedMemory(4096, 4096) == MAP_FAILED && errno == ENOMEM);
    failAllocation = false;
    assert(liveBytes == 0);

    // Native GC allocation asks for exactly its logical size, with alignment
    // guaranteed by exec instead of retaining a generic oversized mapping.
    for (size_t alignment : {size_t(4096), size_t(1024 * 1024)}) {
        caddr_t p = MorphOSMapAlignedMemory(alignment, alignment);
        assert(p != MAP_FAILED && uintptr_t(p) % alignment == 0);
        assert(lastLength == alignment && lastAlignment == alignment);
        assert(liveBytes == alignment);
        zeroes(p, alignment);
        p[0] = 1; p[alignment - 1] = 2;
        assert(!test_munmap(p, alignment) && liveBytes == 0);
    }
    caddr_t odd = MorphOSMapAlignedMemory(4101, 4096);
    assert(odd != MAP_FAILED && uintptr_t(odd) % 4096 == 0);
    assert(lastLength == 4101 && liveBytes == 8192);
    zeroes(odd, 4101);
    assert(!test_munmap(odd, 4101) && liveBytes == 0);

    // Both kinds coexist in the same registry. Neither edge trim releases the
    // native allocation early; only the final surviving interval frees it.
    caddr_t aligned = MorphOSMapAlignedMemory(16384, 4096);
    caddr_t plain = test_mmap(nullptr, 16384, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(aligned != MAP_FAILED && plain != MAP_FAILED);
    zeroes(plain, 16384);
    unsigned beforeFree = frees;
    assert(test_munmap(aligned + 4096, 4096) == -1 && errno == EINVAL);
    assert(!test_munmap(aligned, 4096));
    assert(!test_munmap(aligned + 12288, 4096));
    assert(frees == beforeFree);
    assert(!test_munmap(plain + 8192, 8192) && frees == beforeFree);
    assert(!test_munmap(aligned + 4096, 8192) && frees == beforeFree + 1);
    assert(!test_munmap(plain, 8192) && frees == beforeFree + 2);
    assert(liveBytes == 0);
    assert(test_munmap(aligned, 16384) == -1 && errno == EINVAL);

    // Real host file I/O exercises the unchanged emulated mmap branch, including
    // nonzero offsets, short-file zero-fill and preservation of descriptor position.
    char filename[] = "/tmp/morphos-aligned-file-XXXXXX";
    int fd = mkstemp(filename);
    assert(fd >= 0 && !unlink(filename));
    const char data[] = "abcdefghijk";
    assert(write(fd, data, sizeof(data) - 1) == sizeof(data) - 1);
    assert(lseek(fd, 2, SEEK_SET) == 2);
    caddr_t file = test_mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE, fd, 3);
    assert(file != MAP_FAILED && !memcmp(file, "defghijk", 8));
    zeroes(file + 8, 4096 - 8);
    assert(lseek(fd, 0, SEEK_CUR) == 2);
    assert(!test_munmap(file, 4096));
    beforeFree = frees;
    assert(test_mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE, fd, 100) == MAP_FAILED);
    assert(errno == EIO && frees == beforeFree + 1 && liveBytes == 0);
    assert(lseek(fd, 0, SEEK_CUR) == 2);
    assert(!close(fd));

    // Saturating either allocation API exhausts the shared table. A failed
    // registration returns the newly allocated native block without leaking it.
    caddr_t live[MORPHOS_MMAP_SLOTS];
    for (unsigned i = 0; i < MORPHOS_MMAP_SLOTS; ++i) {
        live[i] = i % 2 ? MorphOSMapAlignedMemory(4096, 4096)
                       : test_mmap(nullptr, 4096, 0, MAP_PRIVATE | MAP_ANON, -1, 0);
        assert(live[i] != MAP_FAILED);
    }
    size_t beforeBytes = liveBytes;
    beforeFree = frees;
    assert(MorphOSMapAlignedMemory(4096, 4096) == MAP_FAILED && errno == ENOMEM);
    assert(liveBytes == beforeBytes && frees == beforeFree + 1);
    assert(test_mmap(nullptr, 4096, 0, MAP_PRIVATE | MAP_ANON, -1, 0) == MAP_FAILED);
    assert(errno == ENOMEM && liveBytes == beforeBytes && frees == beforeFree + 2);
    for (caddr_t p : live) assert(!test_munmap(p, 4096));
    assert(liveBytes == 0);

    // Run the actual GC entry, including its size/alignment assertions, and
    // check helper routing plus the public nullptr OOM convention.
    void* chunk = MapAlignedPages(1024 * 1024, 1024 * 1024);
    assert(chunk && uintptr_t(chunk) % (1024 * 1024) == 0);
    assert(lastLength == 1024 * 1024 && lastAlignment == 1024 * 1024);
    assert(liveBytes == 1024 * 1024);
    assert(!test_munmap(static_cast<caddr_t>(chunk), 1024 * 1024));
    failAllocation = true;
    assert(MapAlignedPages(1024 * 1024, 1024 * 1024) == nullptr);
    assert(errno == ENOMEM && liveBytes == 0);

    // Normal process exit must release backings left by both mapping APIs,
    // including an interval whose head and tail were trimmed without freeing it.
    failAllocation = false;
    plain = test_mmap(nullptr, 16384, 0, MAP_PRIVATE | MAP_ANON, -1, 0);
    aligned = MorphOSMapAlignedMemory(4096, 4096);
    assert(plain != MAP_FAILED && aligned != MAP_FAILED);
    assert(!test_munmap(plain, 4096));
    assert(!test_munmap(plain + 12288, 4096));
    beforeFree = frees;
    assert(liveBytes != 0);
    MorphOSReleaseRemainingMappings();
    assert(liveBytes == 0 && frees == beforeFree + 2);
    for (const auto& entry : sMappings)
        assert(!entry.raw && !entry.user && !entry.len);
    MorphOSReleaseRemainingMappings();
    assert(frees == beforeFree + 2);
    assert(test_munmap(plain + 4096, 8192) == -1 && errno == EINVAL);
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    cpp, binary = path / 'aligned.cpp', path / 'aligned'
    cpp.write_text(prelude + mapping + gc_entry + main)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror', '-pthread',
                    str(cpp), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: actual aligned mmap/GC methods, validation, exact allocation, zero-fill, trims, file offsets, full-table and exit cleanup')
