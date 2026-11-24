#!/usr/bin/env python3
"""Compile the actual executable-memory entry points with and without a backend."""

from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).resolve().parents[3] / "jit/ProcessExecutableMemory.cpp"
text = source.read_text()
methods = []
for name in (
    "InitProcessExecutableMemory",
    "ReleaseProcessExecutableMemory",
    "CanLikelyAllocateMoreExecutableMemory",
    "ReprotectRegion",
):
    start = text.index("js::jit::" + name + "(")
    end = text.index("\n}", start) + 2
    methods.append(
        ("void\n" if name.startswith("Release") else "bool\n") + text[start:end]
    )

harness = (
    r"""
#include <cassert>
#include <cstddef>
#include <cstdlib>
#define MOZ_ASSERT(x) assert(x)
namespace js { namespace jit {
enum class ProtectionSetting { Protected, Writable, Executable };
bool InitProcessExecutableMemory();
void ReleaseProcessExecutableMemory();
bool CanLikelyAllocateMoreExecutableMemory();
bool ReprotectRegion(void*, size_t, ProtectionSetting);
}}
static const size_t MaxCodeBytesPerProcess = 32 * 1024 * 1024;
// The admission reserve is platform policy, not the host's RAM: the MorphOS
// process cap is 32 MB, so ProcessExecutableMemory.cpp keeps a 2 MB reserve
// instead of the ordinary 16 MB one.
#ifdef XP_MORPHOS
static const size_t ReserveBytes = 2 * 1024 * 1024;
#else
static const size_t ReserveBytes = 16 * 1024 * 1024;
#endif
struct TestMemory {
    bool forbidden = false, initResult = true;
    unsigned initCalls = 0, releaseCalls = 0, bytesCalls = 0;
    size_t used = 0;
    bool init() { if (forbidden) std::abort(); ++initCalls; return initResult; }
    void release() { if (forbidden) std::abort(); ++releaseCalls; }
    size_t bytesAllocated() { if (forbidden) std::abort(); ++bytesCalls; return used; }
} execMemory;
"""
    + "\n".join(methods)
    + r"""
int main() {
    // This harness deliberately has no mprotect/ProtectionSettingToFlags or
    // page-accounting implementation for the permanently-RWX MorphOS path.
    assert(js::jit::ReprotectRegion(nullptr, 0, js::jit::ProtectionSetting::Executable));
#ifdef JS_CODEGEN_NONE
    // Every allocator access is fatal: NONE must not reserve/release an arena
    // or even query its accounting during GC's admission check.
    execMemory.forbidden = true;
    assert(js::jit::InitProcessExecutableMemory());
    assert(!js::jit::CanLikelyAllocateMoreExecutableMemory());
    js::jit::ReleaseProcessExecutableMemory();
    assert(!execMemory.initCalls && !execMemory.releaseCalls && !execMemory.bytesCalls);
#else
    assert(js::jit::InitProcessExecutableMemory());
    execMemory.initResult = false;
    assert(!js::jit::InitProcessExecutableMemory());
    assert(execMemory.initCalls == 2);
    // Admission is bytesAllocated() + ReserveBytes <= MaxCodeBytesPerProcess.
    // Assert the exact boundary on both sides and the hard cap, so the check
    // fails if the reserve is dropped or the pool is over-admitted; nothing
    // here depends on how much RAM the host happens to have.
    execMemory.used = 0;
    assert(js::jit::CanLikelyAllocateMoreExecutableMemory());
    execMemory.used = MaxCodeBytesPerProcess - ReserveBytes - 1;
    assert(js::jit::CanLikelyAllocateMoreExecutableMemory());
    execMemory.used = MaxCodeBytesPerProcess - ReserveBytes;
    assert(js::jit::CanLikelyAllocateMoreExecutableMemory());
    execMemory.used = MaxCodeBytesPerProcess - ReserveBytes + 1;
    assert(!js::jit::CanLikelyAllocateMoreExecutableMemory());
    execMemory.used = MaxCodeBytesPerProcess;
    assert(!js::jit::CanLikelyAllocateMoreExecutableMemory());
    assert(execMemory.bytesCalls >= 5);
    js::jit::ReleaseProcessExecutableMemory();
    assert(execMemory.releaseCalls == 1);
#endif
}
"""
)
# Required for the range-for initializer lists in the ordinary-backend case.
harness = "#include <initializer_list>\n" + harness
with tempfile.TemporaryDirectory(prefix="powerfox-nojit-memory-") as directory:
    cpp = Path(directory) / "check.cpp"
    cpp.write_text(harness)
    for variant, flags in (
        ("none", ["-DJS_CODEGEN_NONE"]),
        ("jit", ["-DJS_CODEGEN_PPC_OSX"]),
    ):
        executable = Path(directory) / variant
        subprocess.run(
            [
                "c++",
                "-std=c++11",
                "-Wall",
                "-Wextra",
                "-Wno-unused-parameter",
                "-DXP_MORPHOS",
                *flags,
                str(cpp),
                "-o",
                str(executable),
            ],
            check=True,
        )
        subprocess.run([str(executable)], check=True)
        print(variant + ": actual executable-memory methods PASS")

# Compare the complete emitted DOM-call methods, including all paired stack
# adjustments and offsets. Real PPC must match the previous MorphOS ABI;
# NONE must match the ordinary non-MorphOS path with no PPC instruction use.
generator = (source.parent / "CodeGenerator.cpp").read_text()
dom_methods = []
for name in ("visitCallDOMNative", "visitGetDOMProperty", "visitSetDOMProperty"):
    start = generator.index("CodeGenerator::" + name + "(")
    end = generator.index("\n}", start) + 2
    dom_methods.append("void\n" + generator[start:end])
dom_source = "\n".join(dom_methods)
old_guard_source = dom_source.replace(
    "defined(XP_MORPHOS) && defined(JS_CODEGEN_PPC_OSX)", "defined(XP_MORPHOS)"
)


def preprocess(code, *defines):
    return subprocess.check_output(
        ["c++", "-E", "-P", "-x", "c++", *["-D" + flag for flag in defines], "-"],
        input=code,
        text=True,
    )


ppc = preprocess(dom_source, "XP_MORPHOS", "JS_CODEGEN_PPC_OSX")
assert ppc == preprocess(old_guard_source, "XP_MORPHOS", "JS_CODEGEN_PPC_OSX")
none = preprocess(dom_source, "XP_MORPHOS", "JS_CODEGEN_NONE")
assert none == preprocess(dom_source, "JS_CODEGEN_NONE")
assert "masm.addi(" in ppc and "masm.addi(" not in none
print("actual DOM-call emission: PPC ABI unchanged; NONE uses generic stack path PASS")
