#!/usr/bin/env python3
"""Extract the real PPC rotate/encoders and generate a native instruction test.

Usage: build-native-rotate64.py --source <MacroAssembler-ppc-inl.h> --output test.c
Compile the generated C with ppc-morphos-gcc -O2 -noixemul -Wl,--build-id=none.
An old emitter must return 1; a repaired emitter must return 0.
"""
from pathlib import Path
import argparse
import hashlib
import re
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--platform', type=Path, default=Path(__file__).resolve().parents[5])
parser.add_argument('--source', type=Path)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
source = args.source or args.platform / 'js/src/jit/osxppc/MacroAssembler-ppc-inl.h'
text = source.read_text()
assembler = (args.platform / 'js/src/jit/osxppc/Assembler-ppc.cpp').read_text()
header = (args.platform / 'js/src/jit/osxppc/Assembler-ppc.h').read_text()

def method(body, signature):
    start = body.index(signature)
    opening = body.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (body[end] == '{') - (body[end] == '}')
        end += 1
    return body[start:end] + '\n'

rotate = method(text, 'inline void\nMacroAssembler::rotateLeft64(Imm32')
shift_left = method(assembler, 'BufferOffset Assembler::x_slwi(')
shift_right = method(assembler, 'BufferOffset Assembler::x_srwi(')
move = method(assembler, 'BufferOffset Assembler::x_mr(')
macro_start = assembler.index('#define DEF_BITALU2(op)')
macro_end = assembler.index('\n        DEF_BITALU2(andc)', macro_start)
bit_alu = assembler[macro_start:macro_end] + '\nDEF_BITALU2(or_)\n'
constants = '\n'.join('constexpr uint32_t %s = %s;' % (name, re.search(r'\b' + name + r'\s*=\s*(0x[0-9A-Fa-f]+)', header).group(1))
                      for name in ('PPC_rlwinm', 'PPC_or_', 'PPC_blr'))
prefix = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#define MOZ_ASSERT assert
#define JSPW(x, ...) return writeInst(x)
#define _RD uint32_t(rd.code())
#define _RS uint32_t(rs.code())
#define _RB uint32_t(rb.code())
struct Register { unsigned id; unsigned code() const { return id; } };
struct Register64 {
    Register high, low;
    bool operator!=(Register64 r) const { return high.id != r.high.id || low.id != r.low.id; }
};
struct Imm32 { int32_t value; };
struct BufferOffset {};
const Register addressTempRegister{12};
struct Assembler {
    std::vector<uint32_t> code;
    BufferOffset writeInst(uint32_t word) { code.push_back(word); return {}; }
    BufferOffset x_slwi(Register, Register, int);
    BufferOffset x_srwi(Register, Register, int);
    BufferOffset x_mr(Register, Register);
    BufferOffset or_(Register, Register, Register);
    BufferOffset or__rc(Register, Register, Register);
};
struct MacroAssembler : Assembler {
    void rotateLeft64(Imm32, Register64, Register64, Register);
    void move64(Register64 input, Register64 dest) {
        assert(input.high.id != dest.low.id && input.low.id != dest.high.id);
        x_mr(dest.high, input.high); x_mr(dest.low, input.low);
    }
};
'''
emitter_main = r'''
int main() {
    for (unsigned alias = 0; alias < 2; ++alias) {
        for (unsigned count = 0; count < 64; ++count) {
            MacroAssembler masm;
            Register64 input{{3}, {4}}, output = alias ? input : Register64{{6}, {7}};
            masm.rotateLeft64({int32_t(count)}, input, output, {5});
            if (!alias) masm.move64(output, input);
            masm.writeInst(PPC_blr);
            std::printf("%u %u", alias, count);
            for (uint32_t word : masm.code) std::printf(" %08x", word);
            std::puts("");
        }
    }
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    cpp, exe = path / 'emit.cpp', path / 'emit'
    cpp.write_text(prefix + constants + shift_left + shift_right + bit_alu + move + rotate + emitter_main)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror', str(cpp), '-o', str(exe)], check=True)
    emitted = subprocess.check_output([str(exe)], text=True).splitlines()

sha = hashlib.sha256(rotate.encode()).hexdigest()
lines = [f'/* Generated from actual rotateLeft64; method SHA256 {sha}. */',
         '/* Static leaf code: args high=r3,low=r4; return high=r3,low=r4; scratch r5/r6/r7/r12. */',
         '#include <stdint.h>', '#include <stdio.h>',
         'typedef uint64_t (*Rotate)(uint32_t, uint32_t);']
names = [[], []]
for row in emitted:
    alias, count, *words = row.split()
    name = f'rotate64_a{alias}_n{count}'
    names[int(alias)].append(name)
    lines += [f'extern uint64_t {name}(uint32_t, uint32_t);', '__asm__(',
              '".text\\n.align 2\\n"', f'".globl {name}\\n.type {name},@function\\n{name}:\\n"']
    lines.extend(f'".long 0x{word}\\n"' for word in words)
    lines += [f'".size {name},.-{name}\\n");']
lines += ['static Rotate const rotations[2][64] = {',
          '{' + ','.join(names[0]) + '},', '{' + ','.join(names[1]) + '}', '};']
lines += [r'''
static uint64_t reference(uint64_t value, unsigned count) {
    return count ? (value << count) | (value >> (64 - count)) : value;
}
int main(void) {
    static const uint64_t boundaries[] = {
        UINT64_C(0), UINT64_C(1), UINT64_C(0xffffffffffffffff),
        UINT64_C(0x8000000000000000), UINT64_C(0x0123456789abcdef),
        UINT64_C(0xfedcba9876543210)
    };
    unsigned checks = 0, failures = 0, sample;
    uint64_t random = UINT64_C(1);
    for (sample = 0; sample < 134; ++sample) {
        uint64_t value;
        unsigned alias, count;
        if (sample < sizeof(boundaries) / sizeof(boundaries[0])) value = boundaries[sample];
        else {
            random = random * UINT64_C(6364136223846793005) + 1;
            value = random;
        }
        for (alias = 0; alias < 2; ++alias) {
            for (count = 0; count < 64; ++count) {
                uint64_t actual = rotations[alias][count]((uint32_t)(value >> 32), (uint32_t)value);
                uint64_t expected = reference(value, count);
                ++checks;
                if (actual != expected) {
                    if (failures < 4) printf("ROTATE64 mismatch alias=%u count=%u input=%08lx%08lx actual=%08lx%08lx expected=%08lx%08lx\n",
                        alias, count, (unsigned long)(value >> 32), (unsigned long)(uint32_t)value,
                        (unsigned long)(actual >> 32), (unsigned long)(uint32_t)actual,
                        (unsigned long)(expected >> 32), (unsigned long)(uint32_t)expected);
                    ++failures;
                }
            }
        }
    }
    printf("MORPHOS_ROTATE64_%s checks=%u failures=%u\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
''']
args.output.write_text('\n'.join(lines) + '\n')
print(f'Wrote {args.output}: 128 native leaf functions; method SHA256 {sha}')
