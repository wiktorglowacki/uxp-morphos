#!/usr/bin/env python3
"""Run production ABI argument and process-option logic with host test doubles."""
from pathlib import Path
import subprocess
import re
import tempfile

src = Path(__file__).resolve().parents[3]
assembler = (src / 'jit/osxppc/Assembler-ppc.cpp').read_text()
args = assembler[assembler.index('ABIArg\nABIArgGenerator::next('):assembler.index('// XXX?')]
api = (src / 'jsapi.cpp').read_text()
start = api.index('JS_PUBLIC_API(void)\nJS::ApplyMorphOSJitOptions(')
options = api[start:api.index('\n#endif', start)]
prefix = r'''
#include <cassert>
#include <cstdlib>
#include <stdexcept>
#define MOZ_CRASH(message) throw std::runtime_error(message)
enum class MIRType { Int32, Pointer, Float32, Double };
struct Register {
    using Code = int;
    int code;
    static Register FromCode(Code n) { return {n}; }
};
using FloatRegister = Register;
struct ABIArg { int code; ABIArg(Register r) : code(r.code) {} ABIArg() : code(-1) {} };
struct ABIArgGenerator {
    int usedGPRs_ = 0, usedFPRs_ = 0;
    ABIArg current_;
    ABIArg next(MIRType);
};
#define JS_PUBLIC_API(type) type
namespace JS {
struct ContextOptions {
    bool baseline = true, ion = true, regexp = true;
    ContextOptions& setBaseline(bool b) { baseline = b; return *this; }
    ContextOptions& setIon(bool b) { ion = b; return *this; }
    ContextOptions& setNativeRegExp(bool b) { regexp = b; return *this; }
};
void ApplyMorphOSJitOptions(ContextOptions&);
}
'''
main = r'''
int main() {
    ABIArgGenerator a;
    assert(a.next(MIRType::Double).code == 1);
#ifdef XP_MORPHOS
    assert(a.next(MIRType::Int32).code == 3);
#else
    assert(a.next(MIRType::Int32).code == 5);
#endif
    assert(a.next(MIRType::Double).code == 2);
#ifdef XP_MORPHOS
    assert(a.next(MIRType::Pointer).code == 4);
    unsetenv("PF_NOJIT");
    unsetenv("PF_JIT");
    JS::ContextOptions untouched;
    untouched.setIon(false);
    JS::ApplyMorphOSJitOptions(untouched);
    assert(untouched.baseline && !untouched.ion && untouched.regexp);
    for (int tier = 0; tier <= 2; tier++) {
        const char* levels[] = {"0", "1", "2"};
        setenv("PF_JIT", levels[tier], 1);
        JS::ContextOptions o;
        o.setBaseline(false).setIon(false).setNativeRegExp(false);
        JS::ApplyMorphOSJitOptions(o);
        assert(o.baseline == (tier >= 1) && o.ion == (tier == 2));
        assert(o.regexp == (tier >= 1));
        setenv("PF_NOJIT", "1", 1);
        o = JS::ContextOptions();
        JS::ApplyMorphOSJitOptions(o);
        assert(!o.baseline && !o.ion && !o.regexp);
        unsetenv("PF_NOJIT");
    }
#else
    assert(a.next(MIRType::Pointer).code == 8);
#endif
    ABIArgGenerator full;
    for (int i = 0; i != 8; i++) assert(full.next(MIRType::Int32).code == i + 3);
    bool overflow = false;
    try { full.next(MIRType::Int32); } catch (std::runtime_error&) { overflow = true; }
    assert(overflow);
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    code = path / 'abi.cpp'
    code.write_text(prefix + args + '\n#ifdef XP_MORPHOS\n' + options + '\n#endif\n' + main)
    for morphos in (False, True):
        command = ['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror']
        if morphos:
            command.append('-DXP_MORPHOS')
        subprocess.run(command + [str(code), '-o', str(path / 'abi')], check=True)
        subprocess.run([str(path / 'abi')], check=True)
for source in src.rglob('*'):
    if source.suffix not in ('.cpp', '.h'):
        continue
    text = source.read_text()
    if not re.search(r'MorphOS(?:Trace|Stage|Mark)\(', text):
        continue
    text = re.sub(r'^\s*#\s*include[^\n]*\n', '', text, flags=re.M)
    result = subprocess.run(['c++', '-E', '-P', '-x', 'c++', '-DJS_CODEGEN_X64',
                             '-DXP_UNIX', '-'], input=text, text=True,
                            capture_output=True, check=True)
    assert not re.search(r'MorphOS(?:Trace|Stage|Mark)\(|MORPHOS_STAGE_',
                         result.stdout), source
print('PASS: MorphOS/Darwin argument slots, process overrides and non-MorphOS diagnostic guards')
