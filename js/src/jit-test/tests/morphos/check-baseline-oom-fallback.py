#!/usr/bin/env python3
"""Run actual Baseline admission/compile/debug rollback methods with injected failures."""
from pathlib import Path
import subprocess
import sys
import tempfile

backend = Path(__file__).resolve().parents[3] / 'jit'
source = Path(sys.argv[1]) if len(sys.argv) > 1 else backend / 'BaselineJIT.cpp'


def method(text, signature):
    start = text.index(signature)
    return text[start:text.index('\n}\n', start) + 3]


text = source.read_text()
methods = '\n'.join([
    method(text, 'MethodStatus\njit::BaselineCompile('),
    method(text, 'static MethodStatus\nCanEnterBaselineJIT('),
    method((backend / 'BaselineDebugModeOSR.cpp').read_text(),
           'static bool\nRecompileBaselineScriptForDebugMode('),
])

prefix = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <sys/resource.h>
#define MOZ_ASSERT assert
#define MOZ_ASSERT_IF(condition, assertion) assert(!(condition) || (assertion))
#define JitSpew(...) ((void)0)
#define MorphOSStage(...) ((void)0)
enum MethodStatus { Method_Error, Method_CantCompile, Method_Skipped, Method_Compiled };
enum class Exception { None, OOM, Other };
struct Scenario {
    MethodStatus status = Method_Compiled;
    Exception exception = Exception::None;
    bool budget = true, compartment = true, init = true;
} scenario;
struct Counts {
    unsigned compiles = 0, recoveries = 0, canonical = 0;
    unsigned arenas = 0, contexts = 0, compilers = 0, destroyed = 0;
    bool forceDebug = false;
} counts;
struct JSRuntime { bool hadOutOfMemory = false; } runtime;
struct JSContext;
struct JSCompartment {
    bool ensureJitCompartmentExists(JSContext*);
} compartment;
struct JSContext {
    Exception exception = Exception::None;
    JSRuntime* runtime() { return &::runtime; }
    JSCompartment* compartment() { return &::compartment; }
    bool isThrowingOutOfMemory() { return exception == Exception::OOM; }
    void recoverFromOutOfMemory() {
        assert(isThrowingOutOfMemory());
        // The actual BaselineCompile wrapper must have unwound every scope.
        assert(!counts.arenas && !counts.contexts && !counts.compilers);
        ++counts.recoveries;
        exception = Exception::None;
    }
};
static void ReportOutOfMemory(JSContext* cx) {
    cx->runtime()->hadOutOfMemory = true;
    cx->exception = Exception::OOM;
}
bool JSCompartment::ensureJitCompartmentExists(JSContext* cx) {
    if (!scenario.compartment) ReportOutOfMemory(cx);
    return scenario.compartment;
}
struct BaselineScript {
    static const uint32_t MAX_JSSCRIPT_LENGTH = 0x0fffffffu;
    static const uint32_t MAX_JSSCRIPT_SLOTS = 0xffffu;
    bool debug = false;
    bool hasDebugInstrumentation() const { return debug; }
} compiledScript;
BaselineScript* const BASELINE_DISABLED_SCRIPT = reinterpret_cast<BaselineScript*>(1);
struct JSScript {
    BaselineScript* baseline = nullptr;
    uint32_t warmup = 1;
    bool hasBaselineScript() const { return baseline && baseline != BASELINE_DISABLED_SCRIPT; }
    bool canBaselineCompile() const { return baseline != BASELINE_DISABLED_SCRIPT; }
    BaselineScript* baselineScript() { assert(hasBaselineScript()); return baseline; }
    void setBaselineScript(JSRuntime*, BaselineScript* value) { baseline = value; }
    void ensureNonLazyCanonicalFunction() { ++counts.canonical; }
    uint32_t length() const { return 1; }
    uint32_t nslots() const { return 1; }
    uint32_t incWarmUpCounter() { return ++warmup; }
};
using HandleScript = JSScript*;
struct InterpreterFrame {
    bool debug = false;
    bool isDebuggee() const { return debug; }
};
struct { uint32_t baselineWarmUpThreshold = 1; } JitOptions;
static bool CanLikelyAllocateMoreExecutableMemory() { return scenario.budget; }
namespace jit {
static bool IsBaselineEnabled(JSContext*) { return true; }
MethodStatus BaselineCompile(JSContext*, JSScript*, bool forceDebugInstrumentation = false);
}
using jit::BaselineCompile;
using jit::IsBaselineEnabled;
namespace Debugger { enum IsObserving { NotObserving, Observing }; }
struct TempAllocator;
struct LifoAlloc {
    TempAllocator* allocation = nullptr;
    explicit LifoAlloc(unsigned) { ++counts.arenas; }
    ~LifoAlloc();
    template<class T> T* new_(LifoAlloc* owner) {
        T* result = new T(owner);
        allocation = result;
        return result;
    }
};
struct TempAllocator {
    static const unsigned PreferredLifoChunkSize = 4096;
    explicit TempAllocator(LifoAlloc*) {}
};
LifoAlloc::~LifoAlloc() { delete allocation; --counts.arenas; }
struct JitContext {
    JitContext(JSContext*, TempAllocator*) { ++counts.contexts; }
    ~JitContext() { --counts.contexts; }
};
struct BaselineCompiler {
    JSContext* cx;
    JSScript* script;
    BaselineCompiler(JSContext* context, TempAllocator&, JSScript* target)
        : cx(context), script(target) { ++counts.compilers; }
    ~BaselineCompiler() { --counts.compilers; ++counts.destroyed; }
    bool init() { return scenario.init; }
    void setCompileDebugInstrumentation() { counts.forceDebug = true; }
    MethodStatus compile() {
        ++counts.compiles;
        if (scenario.exception == Exception::OOM) ReportOutOfMemory(cx);
        else cx->exception = scenario.exception;
        if (scenario.status == Method_Compiled) {
            compiledScript.debug = counts.forceDebug;
            script->setBaselineScript(cx->runtime(), &compiledScript);
        }
        return scenario.status;
    }
};
'''

main = r'''
static void reset() {
    assert(!counts.arenas && !counts.contexts && !counts.compilers);
    scenario = Scenario(); counts = Counts(); runtime = JSRuntime();
    compiledScript = BaselineScript();
}
static void assertClean() {
    assert(!counts.arenas && !counts.contexts && !counts.compilers);
}
static void controls() {
    for (Exception error : {Exception::None, Exception::Other}) {
        reset(); JSContext cx; JSScript script;
        scenario.status = Method_Error; scenario.exception = error;
        assert(CanEnterBaselineJIT(&cx, &script, nullptr) == Method_Error);
        assert(cx.exception == error && script.canBaselineCompile());
        assert(counts.recoveries == 0 && counts.compiles == 1 && counts.destroyed == 1);
        assertClean();
    }
    reset(); {
        JSContext cx; JSScript script;
        assert(CanEnterBaselineJIT(&cx, &script, nullptr) == Method_Compiled);
        assert(script.baseline == &compiledScript && counts.compiles == 1);
        assert(cx.exception == Exception::None && counts.recoveries == 0);
        assertClean();
    }
    reset(); {
        JSContext cx; JSScript script;
        script.baseline = &compiledScript;
        scenario.status = Method_Error; scenario.exception = Exception::OOM;
        assert(CanEnterBaselineJIT(&cx, &script, nullptr) == Method_Compiled);
        assert(script.baseline == &compiledScript && counts.compiles == 0);
    }
    for (bool pressure : {false, true}) {
        reset(); JSContext cx; JSScript script;
        if (pressure) scenario.budget = false;
        else script.warmup = 0;
        assert(CanEnterBaselineJIT(&cx, &script, nullptr) == Method_Skipped);
        assert(script.canBaselineCompile() && counts.compiles == 0);
    }
    reset(); {
        JSContext cx; JSScript script; scenario.compartment = false;
        assert(CanEnterBaselineJIT(&cx, &script, nullptr) == Method_Error);
        assert(cx.isThrowingOutOfMemory() && counts.recoveries == 0);
        assert(script.canBaselineCompile() && counts.compiles == 0);
    }
    // Required debugger recompilation must roll back both enabling and disabling.
    for (bool wasDebug : {false, true}) {
        reset(); JSContext cx; JSScript script; BaselineScript old;
        old.debug = wasDebug; script.baseline = &old;
        scenario.status = Method_Error; scenario.exception = Exception::OOM;
        Debugger::IsObserving observing = wasDebug ? Debugger::NotObserving : Debugger::Observing;
        assert(!RecompileBaselineScriptForDebugMode(&cx, &script, observing));
        assert(script.baseline == &old && cx.isThrowingOutOfMemory());
        assert(counts.recoveries == 0 && counts.compiles == 1 && counts.destroyed == 1);
        assert(counts.forceDebug == !wasDebug);
        assertClean();
    }
    puts("PASS controls: non-OOM errors, success, existing code, admission, cleanup and debugger rollback");
    fflush(stdout);
}
static void optionalOOM(bool osr, bool initFailure) {
    reset(); JSContext cx; JSScript script; InterpreterFrame frame;
    frame.debug = true;
    scenario.status = Method_Error; scenario.exception = Exception::OOM;
    scenario.init = !initFailure;
    MethodStatus status = CanEnterBaselineJIT(&cx, &script, osr ? &frame : nullptr);
#ifdef XP_MORPHOS
    assert(status == Method_CantCompile);
    assert(cx.exception == Exception::None && !script.canBaselineCompile());
    assert(counts.recoveries == 1 && runtime.hadOutOfMemory);
    unsigned attempts = counts.compiles, destroyed = counts.destroyed;
    assert(CanEnterBaselineJIT(&cx, &script, osr ? &frame : nullptr) == Method_Skipped);
    assert(counts.compiles == attempts && counts.destroyed == destroyed);
#else
    assert(status == Method_Error && cx.isThrowingOutOfMemory());
    assert(script.canBaselineCompile() && counts.recoveries == 0);
#endif
    assert(counts.destroyed == 1);
    assert(counts.forceDebug == (osr && !initFailure));
    assertClean();
}
int main() {
    struct rlimit noCore = {0, 0};
    setrlimit(RLIMIT_CORE, &noCore);
    controls();
    for (bool osr : {false, true})
        for (bool initFailure : {false, true}) optionalOOM(osr, initFailure);
    puts("PASS actual Baseline entry/compile: optional OOM fallback, one attempt, cleanup and platform scope");
}
'''

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    code = path / 'baseline-oom.cpp'
    code.write_text(prefix + methods + main)
    for morphos in (False, True):
        binary = path / ('morphos' if morphos else 'other-platform')
        command = ['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror']
        if morphos:
            command += ['-DXP_MORPHOS']
        command += [str(code), '-o', str(binary)]
        subprocess.run(command, check=True)
        subprocess.run([str(binary)], check=True)
