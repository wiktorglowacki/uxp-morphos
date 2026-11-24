#!/usr/bin/env python3
"""Run the actual PPC integer clamp with 32-bit instruction semantics."""
from pathlib import Path
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[3] / 'jit/osxppc/MacroAssembler-ppc.cpp'
text = source.read_text()
start = text.index('void\nMacroAssemblerPPCCompat::clampIntToUint8(')
method = text[start:text.index('\n}\n', start) + 3]
prefix = r'''
#include <cassert>
#include <cstdint>
#include <initializer_list>
#include <map>
#define ispew(message) ((void)0)
struct Register { unsigned code; };
struct BufferOffset {};
struct Assembler { enum Condition { BelowOrEqual }; };
const Register tempRegister{0}, addressTempRegister{12}, stackPointerRegister{1};
struct MacroAssemblerPPCCompat : Assembler {
    uint32_t gpr[32] = {};
    std::map<uint32_t, uint32_t> memory;
    int comparison = 0;
    bool skip = false;
    void clampIntToUint8(Register);
    void x_mr(Register d, Register s) { if (!skip) gpr[d.code] = gpr[s.code]; }
    void srawi(Register d, Register s, unsigned n) { if (!skip) gpr[d.code] = uint32_t(int32_t(gpr[s.code]) >> n); }
    void xor_(Register d, Register a, Register b) { if (!skip) gpr[d.code] = gpr[a.code] ^ gpr[b.code]; }
    void nor(Register d, Register a, Register b) { if (!skip) gpr[d.code] = ~(gpr[a.code] | gpr[b.code]); }
    void subf(Register d, Register a, Register b) { if (!skip) gpr[d.code] = gpr[b.code] - gpr[a.code]; }
    void add(Register d, Register a, Register b) { if (!skip) gpr[d.code] = gpr[a.code] + gpr[b.code]; }
    void x_li32(Register d, int32_t v) { if (!skip) gpr[d.code] = uint32_t(v); }
    void andi_rc(Register d, Register s, uint16_t mask) { if (!skip) gpr[d.code] = gpr[s.code] & mask; }
    void stwu(Register s, Register b, int32_t offset) {
        if (!skip) { uint32_t v = gpr[s.code]; gpr[b.code] += uint32_t(offset); memory[gpr[b.code]] = v; }
    }
    void lwz(Register d, Register b, int32_t offset) { if (!skip) gpr[d.code] = memory.at(gpr[b.code] + uint32_t(offset)); }
    void addi(Register d, Register s, int32_t offset) { if (!skip) gpr[d.code] = gpr[s.code] + uint32_t(offset); }
    void cmplwi(Register reg, uint16_t value) {
        comparison = gpr[reg.code] < value ? -1 : gpr[reg.code] > value ? 1 : 0;
    }
    BufferOffset _bc(int offset, Condition condition) {
        assert(offset == 0 && condition == BelowOrEqual);
        skip = comparison <= 0; return {};
    }
    void bindSS(BufferOffset) { skip = false; }
};
'''
main = r'''
void check(uint32_t value) {
    for (unsigned reg : {3u, 5u, 7u, 31u}) {
        MacroAssemblerPPCCompat masm;
        for (unsigned i = 0; i < 32; ++i) masm.gpr[i] = 0x55550000u + i;
        masm.gpr[stackPointerRegister.code] = 0x1000;
        masm.gpr[reg] = value;
        masm.clampIntToUint8({reg});
        int32_t input = int32_t(value);
        uint32_t expected = input < 0 ? 0 : input > 255 ? 255 : uint32_t(input);
        assert(masm.gpr[reg] == expected);
        assert(masm.gpr[stackPointerRegister.code] == 0x1000);
        for (unsigned i = 2; i < 32; ++i) {
            if (i != reg && i != addressTempRegister.code)
                assert(masm.gpr[i] == 0x55550000u + i);
        }
    }
}
int main() {
    for (uint32_t value : {0u, 1u, 127u, 254u, 255u, 256u, 65535u,
                          0x3fffffffu, 0x40000000u, 0x40000001u,
                          0x7ffffffeu, 0x7fffffffu, 0x80000000u, 0xffffffffu})
        check(value);
    uint32_t random = 1;
    for (unsigned i = 0; i < 4096; ++i) {
        random = random * 1664525u + 1013904223u;
        check(random);
    }
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    code, binary = path / 'clamp.cpp', path / 'clamp'
    code.write_text(prefix + method + main)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror', str(code), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: actual PPC int32 clamp, full-range boundaries and preserved registers/stack')
