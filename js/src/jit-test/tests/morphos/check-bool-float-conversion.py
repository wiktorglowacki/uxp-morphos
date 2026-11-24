#!/usr/bin/env python3
"""Exercise actual PPC boolean conversion methods with poisoned scratch GPRs."""
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).resolve().parents[3] / 'jit/osxppc/MacroAssembler-ppc.cpp'
text = source.read_text()


def method(name):
    start = text.index('void\n' + name + '(')
    return text[start:text.index('\n}\n', start) + 3]


methods = '\n'.join(method(name) for name in [
    'MacroAssemblerPPC::convertBoolToInt32',
    'MacroAssemblerPPCCompat::boolValueToDouble',
    'MacroAssemblerPPCCompat::boolValueToFloat32',
])
prefix = r'''
#include <cassert>
#include <cstdint>
#include <initializer_list>
#define ispew(message) ((void)0)
struct Register { unsigned code; };
struct FloatRegister { unsigned code; };
struct ValueOperand {
    Register type, payload;
    Register payloadReg() const { return payload; }
};
const Register addressTempRegister{12};
struct MacroAssemblerPPC {
    uint32_t gpr[32] = {};
    double fpr[32] = {};
    void andi_rc(Register dest, Register src, unsigned mask) {
        gpr[dest.code] = gpr[src.code] & mask;
    }
    void convertBoolToInt32(Register, Register);
    void convertInt32ToDouble(Register src, FloatRegister dest) {
        fpr[dest.code] = double(int32_t(gpr[src.code]));
    }
    void convertInt32ToFloat32(Register src, FloatRegister dest) {
        fpr[dest.code] = float(int32_t(gpr[src.code]));
    }
};
struct MacroAssemblerPPCCompat : MacroAssemblerPPC {
    void boolValueToDouble(const ValueOperand&, FloatRegister);
    void boolValueToFloat32(const ValueOperand&, FloatRegister);
};
'''
main = r'''
int main() {
    for (unsigned payloadReg : {3u, 5u, 14u, 31u}) {
        for (uint32_t payload : {0u, 1u, 0xabcd0000u, 0xabcd0001u}) {
            for (uint32_t poison : {0u, 1u, 93u, 0xffffffffu}) {
                for (bool single : {false, true}) {
                    MacroAssemblerPPCCompat masm;
                    ValueOperand value{{4}, {payloadReg}};
                    masm.gpr[value.type.code] = 0xffff0003u;
                    masm.gpr[value.payload.code] = payload;
                    masm.gpr[addressTempRegister.code] = poison;
                    if (single) masm.boolValueToFloat32(value, {2});
                    else masm.boolValueToDouble(value, {2});
                    assert(masm.fpr[2] == double(payload & 0xff));
                    assert(masm.gpr[value.payload.code] == payload);
                    assert(masm.gpr[value.type.code] == 0xffff0003u);
                    assert(masm.gpr[addressTempRegister.code] == (payload & 0xff));
                }
            }
        }
    }
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    code, binary = path / 'bool-float.cpp', path / 'bool-float'
    code.write_text(prefix + methods + main)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror', str(code),
                    '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: actual PPC boolean-to-float methods, poisoned scratch and preserved inputs')
