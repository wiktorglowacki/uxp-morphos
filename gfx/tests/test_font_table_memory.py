#!/usr/bin/env python3
"""Run the actual font-table reporter without passing static blobs to malloc size."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'thebes/gfxFontEntry.cpp').read_text()
start = source.index('size_t\ngfxFontEntry::FontTableHashEntry::SizeOfExcludingThis(')
method = source[start:source.index('\n}\n', start) + 3]
prelude = r'''
#include <cassert>
#include <cstddef>
namespace mozilla { using MallocSizeOf = size_t (*)(const void*); }
struct hb_blob_t {};
static hb_blob_t empty, owned;
static unsigned calls;
static hb_blob_t* hb_blob_get_empty() { return &empty; }
static size_t measured(const void* pointer) {
    assert(pointer == &owned); // Reject NULL, static singleton and foreign memory.
    ++calls;
    return 128;
}
struct SharedData {
    size_t SizeOfIncludingThis(mozilla::MallocSizeOf) const { return 256; }
};
struct gfxFontEntry {
    struct FontTableHashEntry {
        hb_blob_t* mBlob;
        SharedData* mSharedBlobData;
        size_t SizeOfExcludingThis(mozilla::MallocSizeOf) const;
    };
};
'''
main = r'''
int main() {
    gfxFontEntry::FontTableHashEntry entry = {nullptr, nullptr};
    assert(entry.SizeOfExcludingThis(measured) == 0 && calls == 0);
    entry.mBlob = hb_blob_get_empty();
    assert(entry.SizeOfExcludingThis(measured) == 0 && calls == 0);
    entry.mBlob = &owned;
    assert(entry.SizeOfExcludingThis(measured) == 128 && calls == 1);
    SharedData shared;
    entry.mSharedBlobData = &shared;
    assert(entry.SizeOfExcludingThis(measured) == 384 && calls == 2);
}
'''
with tempfile.TemporaryDirectory(prefix='font-table-memory-') as temp:
    cpp, binary = Path(temp) / 'test.cpp', Path(temp) / 'test'
    cpp.write_text(prelude + method + main)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror',
                    str(cpp), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: actual font-table reporter skips static empty blob and counts owned storage')
