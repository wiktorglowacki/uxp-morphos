#!/usr/bin/env python3
"""Check the actual PPC 64-bit rotate emitter, including in-place Math.random use."""
from pathlib import Path
import subprocess
import sys
import tempfile

source = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[3] / 'jit/osxppc/MacroAssembler-ppc-inl.h'
text = source.read_text()
start = text.index('inline void\nMacroAssembler::rotateLeft64(Imm32')
method = text[start:text.index('\n}\n', start) + 3]
prefix = r'''
#include <cassert>
#include <cstdint>
#include <initializer_list>
struct Register { unsigned code; };
struct Register64 {
    Register high, low;
    bool operator!=(Register64 other) const { return high.code != other.high.code || low.code != other.low.code; }
};
struct Imm32 { int32_t value; };
const Register addressTempRegister{12};
struct MacroAssembler {
    uint32_t gpr[32] = {};
    void rotateLeft64(Imm32, Register64, Register64, Register);
    void move64(Register64 src, Register64 dest) {
        uint32_t high = gpr[src.high.code], low = gpr[src.low.code];
        gpr[dest.high.code] = high; gpr[dest.low.code] = low;
    }
    void x_mr(Register dest, Register src) { gpr[dest.code] = gpr[src.code]; }
    void x_srwi(Register dest, Register src, unsigned shift) {
        assert(shift > 0 && shift < 32); gpr[dest.code] = gpr[src.code] >> shift;
    }
    void x_slwi(Register dest, Register src, unsigned shift) {
        assert(shift > 0 && shift < 32); gpr[dest.code] = gpr[src.code] << shift;
    }
    void or_(Register dest, Register lhs, Register rhs) { gpr[dest.code] = gpr[lhs.code] | gpr[rhs.code]; }
};
'''
main = r'''
void check(uint64_t value) {
    for (int32_t count = -65; count <= 129; ++count) {
        for (bool inPlace : {false, true}) {
            MacroAssembler masm;
            for (unsigned i = 0; i < 32; ++i) masm.gpr[i] = 0x55550000u + i;
            Register64 input{{3}, {4}}, output = inPlace ? input : Register64{{5}, {6}};
            masm.gpr[3] = uint32_t(value >> 32); masm.gpr[4] = uint32_t(value);
            masm.rotateLeft64({count}, input, output, {7});
            unsigned shift = uint32_t(count) & 63;
            uint64_t expected = shift ? (value << shift) | (value >> (64 - shift)) : value;
            uint64_t actual = (uint64_t(masm.gpr[output.high.code]) << 32) | masm.gpr[output.low.code];
            assert(actual == expected);
            for (unsigned i = 0; i < 32; ++i) {
                if (i == output.high.code || i == output.low.code || i == 7 || i == 12) continue;
                uint32_t original = i == 3 ? uint32_t(value >> 32) : i == 4 ? uint32_t(value) : 0x55550000u + i;
                assert(masm.gpr[i] == original);
            }
        }
    }
}
int main() {
    for (uint64_t value : {UINT64_C(0), UINT64_C(1), UINT64_C(0xffffffffffffffff),
                          UINT64_C(0x8000000000000000), UINT64_C(0x0123456789abcdef),
                          UINT64_C(0xfedcba9876543210)}) check(value);
    uint64_t random = 1;
    for (unsigned i = 0; i < 128; ++i) {
        random = random * UINT64_C(6364136223846793005) + 1;
        check(random);
    }
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    code, binary = path / 'rotate.cpp', path / 'rotate'
    code.write_text(prefix + method + main)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror', str(code), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: actual PPC rotate64, all masked counts, in-place/disjoint and preserved registers')
