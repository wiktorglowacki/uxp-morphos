#!/usr/bin/env python3
"""Run extracted PPC round/floor/ceil callers with PPC FP semantics."""

from pathlib import Path
import subprocess
import sys
import tempfile

source = (
    Path(sys.argv[1])
    if len(sys.argv) > 1
    else Path(__file__).resolve().parents[3] / "jit/osxppc/CodeGenerator-ppc.cpp"
)
text = source.read_text()


def method(signature):
    start = text.index(signature)
    return text[start : text.index("\n}\n", start) + 3]


helper = method("static void\nFPRounder(")
callers = "".join(
    method("void\nCodeGeneratorPPC::visit" + name + "(")
    for name in ("Round", "RoundF", "Floor", "FloorF", "Ceil", "CeilF")
)
prefix = r"""
#include <cassert>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <sys/resource.h>
#define MOZ_ASSERT assert
#define ADBlock(message) ((void)0)
struct Register { unsigned code; };
struct FloatRegister { unsigned code; bool operator!=(FloatRegister other) const { return code != other.code; } };
const Register tempRegister{0}, stackPointerRegister{1}, addressTempRegister{12};
const FloatRegister InvalidFloatReg{32}, ScratchDoubleReg{0}, ScratchFloat32Reg{0};
const unsigned cr0 = 0, cr1 = 1;
struct Label {};
struct BufferOffset { unsigned id = 0; };
struct Assembler {
    enum Condition { DoubleGreaterThan, DoubleGreaterThanOrEqual, DoubleLessThanOrEqual,
                     DoubleNotEqual, NotEqual, NonZero, Equal, LessThanOrEqual, SOBit };
    enum Hint { LikelyB };
};
static uint64_t bits(double value) { uint64_t result; memcpy(&result, &value, 8); return result; }
template<class T> T GetBiggestNumberLessThan(T value) { return std::nextafter(value, T(0)); }
struct MacroAssembler : Assembler {
    double fpr[32] = {};
    uint64_t integerBits[32] = {};
    bool isInteger[32] = {};
    uint32_t gpr[32] = {};
    std::map<uint32_t, uint64_t> memory;
    int comparison[8] = {};
    bool invalid = false, bailed = false;
    unsigned rounding = 0, serial = 0, skippedUntil = 0;
    bool active() const { return !bailed && !skippedUntil; }
    void fp(FloatRegister dest, double value) { fpr[dest.code] = value; isInteger[dest.code] = false; }
    uint64_t raw(FloatRegister reg) const { return isInteger[reg.code] ? integerBits[reg.code] : bits(fpr[reg.code]); }
    void point5Double(FloatRegister dest) { if (active()) fp(dest, 0.5); }
    void loadConstantDouble(double value, FloatRegister dest) {
        if (active()) {
            // Real ma_lid uses both reserved GPR scratches and restores SP.
            gpr[0] = uint32_t(bits(value) >> 32); gpr[12] = uint32_t(bits(value));
            fp(dest, value);
        }
    }
    void zeroDouble(FloatRegister dest) { if (active()) fp(dest, 0.0); }
    void fsub(FloatRegister d, FloatRegister a, FloatRegister b) { if (active()) fp(d, fpr[a.code] - fpr[b.code]); }
    void fadd(FloatRegister d, FloatRegister a, FloatRegister b) { if (active()) fp(d, fpr[a.code] + fpr[b.code]); }
    void fsel(FloatRegister d, FloatRegister test, FloatRegister yes, FloatRegister no) {
        if (active()) fp(d, fpr[test.code] >= 0 ? fpr[yes.code] : fpr[no.code]);
    }
    void fcmpu(unsigned cr, FloatRegister a, FloatRegister b) {
        if (!active()) return;
        double x = fpr[a.code], y = fpr[b.code];
        comparison[cr] = std::isnan(x) || std::isnan(y) ? 2 : x < y ? -1 : x > y ? 1 : 0;
    }
    void fcmpu(FloatRegister a, FloatRegister b) { fcmpu(0, a, b); }
    bool matches(Condition condition, unsigned cr) const {
        switch (condition) {
          case DoubleGreaterThan: return comparison[cr] == 1;
          case DoubleGreaterThanOrEqual: return comparison[cr] == 1 || comparison[cr] == 0;
          case DoubleLessThanOrEqual: return comparison[cr] <= 0;
          case DoubleNotEqual: return comparison[cr] == -1 || comparison[cr] == 1;
          case NotEqual: case NonZero: return comparison[cr] != 0;
          case Equal: return comparison[cr] == 0;
          case LessThanOrEqual: return comparison[cr] <= 0;
          case SOBit: return invalid;
        }
        assert(false); return false;
    }
    BufferOffset _bc(int offset, Condition condition, unsigned cr = 0, Hint = LikelyB) {
        assert(offset == 0); BufferOffset branch; branch.id = ++serial;
        if (active() && matches(condition, cr)) skippedUntil = branch.id;
        return branch;
    }
    BufferOffset _b(int offset) {
        assert(offset == 0); BufferOffset branch; branch.id = ++serial;
        if (active()) skippedUntil = branch.id;
        return branch;
    }
    void bindSS(BufferOffset branch) { if (branch.id && skippedUntil == branch.id) skippedUntil = 0; }
    void bc(Condition condition, Label*, unsigned cr = 0) { if (active() && matches(condition, cr)) bailed = true; }
    void stfdu(FloatRegister src, Register base, int offset) {
        if (active()) { gpr[base.code] += uint32_t(offset); memory[gpr[base.code]] = raw(src); }
    }
    void stfd(FloatRegister src, Register base, int offset) { if (active()) memory[gpr[base.code] + offset] = raw(src); }
    void lwz(Register dest, Register base, int offset) {
        if (!active()) return;
        uint32_t address = gpr[base.code] + offset;
        uint64_t value = memory.at(address & ~uint32_t(7));
        gpr[dest.code] = uint32_t((address & 4) ? value : value >> 32);
    }
    void cmpwi(Register src, int value) {
        if (active()) { int32_t x = int32_t(gpr[src.code]); comparison[0] = x < value ? -1 : x > value ? 1 : 0; }
    }
    // PPC cmplwi: unsigned compare of the word, CR0 LT/GT reflect the unsigned
    // result, so a later LessThanOrEqual branch is an unsigned <=.
    void cmplwi(Register src, unsigned value) {
        if (active()) { uint32_t x = gpr[src.code]; comparison[0] = x < value ? -1 : x > value ? 1 : 0; }
    }
    // PPC subf: rt = rb - ra, i.e. the operands read reversed.
    void subf(Register rt, Register ra, Register rb) {
        if (active()) gpr[rt.code] = gpr[rb.code] - gpr[ra.code];
    }
    void addi(Register dest, Register src, int value) { if (active()) gpr[dest.code] = gpr[src.code] + uint32_t(value); }
    void x_li32(Register dest, int value) { if (active()) gpr[dest.code] = uint32_t(value); }
    void mtfsb0(unsigned bit) {
        if (active()) { if (bit == 23) invalid = false; else rounding &= ~(1u << (31 - bit)); }
    }
    void mtfsb1(unsigned bit) { if (active()) rounding |= 1u << (31 - bit); }
    void mtfsfi(unsigned field, unsigned value) { assert(field == 7); if (active()) rounding = value & 3; }
    void fctiw(FloatRegister dest, FloatRegister src) {
        if (!active()) return;
        double value = fpr[src.code];
        double integer = rounding == 3 ? floor(value) : rounding == 2 ? ceil(value) : rounding == 1 ? trunc(value) : nearbyint(value);
        invalid = !std::isfinite(integer) || integer < INT32_MIN || integer > INT32_MAX;
        integerBits[dest.code] = invalid ? 0x80000000u : uint32_t(int32_t(integer));
        isInteger[dest.code] = true;
    }
    void fctiwz(FloatRegister dest, FloatRegister src) {
        unsigned saved = rounding; rounding = 1; fctiw(dest, src); rounding = saved;
    }
    void mcrfs(unsigned cr, unsigned field) { assert(cr == 0 && field == 5); if (active()) comparison[cr] = 0; }
};
struct LRound {
    int input() const { return 3; } int temp() const { return 4; } int output() const { return 3; }
    void* snapshot() const { return nullptr; }
};
struct LRoundF : LRound {};
struct LFloor : LRound {};
struct LFloorF : LRound {};
struct LCeil : LRound {};
struct LCeilF : LRound {};
static Register ToRegister(int index) { return {unsigned(index)}; }
static FloatRegister ToFloatRegister(int index) { return {unsigned(index)}; }
struct CodeGeneratorPPC {
    MacroAssembler masm;
    void visitRound(LRound*);
    void visitRoundF(LRoundF*);
    void visitFloor(LFloor*);
    void visitFloorF(LFloorF*);
    void visitCeil(LCeil*);
    void visitCeilF(LCeilF*);
    void bailoutFrom(Label*, void*) {}
};
"""
main = r"""
static double reference(double value, unsigned operation) {
    if (!std::isfinite(value) || value == 0) return value;
    if (operation == 1) return floor(value);
    if (operation == 2) return ceil(value);
    double integer = floor(value);
    if (value - integer >= 0.5) ++integer;
    return integer == 0 ? std::copysign(0.0, value) : integer;
}
static void check(double input, bool float32, unsigned operation) {
    if (float32) input = double(float(input));
    CodeGeneratorPPC codegen;
    auto& masm = codegen.masm;
    for (unsigned reg = 0; reg < 32; ++reg) { masm.fpr[reg] = 100 + reg; masm.gpr[reg] = 0x55550000u + reg; }
    masm.gpr[1] = 0x1000; masm.fpr[3] = input;
    if (operation == 0) {
        if (float32) { LRoundF lir; codegen.visitRoundF(&lir); }
        else { LRound lir; codegen.visitRound(&lir); }
    } else if (operation == 1) {
        if (float32) { LFloorF lir; codegen.visitFloorF(&lir); }
        else { LFloor lir; codegen.visitFloor(&lir); }
    } else {
        if (float32) { LCeilF lir; codegen.visitCeilF(&lir); }
        else { LCeil lir; codegen.visitCeil(&lir); }
    }
    assert(masm.gpr[1] == 0x1000 && masm.rounding == 0);
    assert(bits(masm.fpr[3]) == bits(input));
    for (unsigned reg = 0; reg < 32; ++reg) {
        if (reg != 0 && reg != 3 && reg != 4) assert(masm.fpr[reg] == 100 + reg);
        if (reg != 0 && reg != 1 && reg != 3 && reg != 12) assert(masm.gpr[reg] == 0x55550000u + reg);
    }
    double expected = reference(input, operation);
    // The bailout is the emitted per-operation decision, not just "out of
    // range". The no-fudge floor/ceil trunc side ends in one unsigned
    // saturation test (fctiwz result - INT_MAX <= 1), so an in-range result
    // landing exactly on INT_MAX (floor, non-negative input) or INT_MIN (ceil,
    // non-positive input) also bails and is redone on the MIR slow path.
    bool mustBail = !std::isfinite(expected) || expected < INT32_MIN || expected > INT32_MAX ||
                    (expected == 0 && std::signbit(expected)) ||
                    (operation == 1 && input >= 0 && expected == double(INT32_MAX)) ||
                    (operation == 2 && input <= 0 && expected == double(INT32_MIN));
    assert(masm.bailed == mustBail);
    if (!masm.bailed && int32_t(masm.gpr[3]) != expected) {
        printf("ROUND mismatch operation=%u float32=%d input=%.17g actual=%d expected=%.17g\n", operation, float32, input, int32_t(masm.gpr[3]), expected);
        fflush(stdout);
        assert(false);
    }
}
int main() {
    struct rlimit limit = {0, 0}; setrlimit(RLIMIT_CORE, &limit);
    for (unsigned operation : {0u, 1u, 2u}) for (bool single : {false, true}) {
        check(0.49999999999999994, single, operation);
        for (double value : {0.0, -0.0, 0.5, -0.5, 1.5, -1.5, 0.25, -0.25,
                              -2147483648.0, 2147483647.0, 2147483647.5,
                              2147483646.0, -2147483647.0,
                              2147483648.0, -2147483648.5, -2147483649.0,
                              ldexp(1.0, -1074), -ldexp(1.0, -1074),
                              ldexp(1.0, -1022), -ldexp(1.0, -1022),
                              ldexp(1.0, -149), -ldexp(1.0, -149),
                              double(INFINITY), double(-INFINITY), double(NAN)}) check(value, single, operation);
        for (int whole = -100; whole <= 100; ++whole) {
            double tie = whole + 0.5;
            check(tie, single, operation); check(std::nextafter(tie, -INFINITY), single, operation); check(std::nextafter(tie, INFINITY), single, operation);
            check(whole, single, operation);
            check(std::nextafter(double(whole), -INFINITY), single, operation);
            check(std::nextafter(double(whole), INFINITY), single, operation);
            if (single) {
                check(std::nextafter(float(tie), -INFINITY), single, operation);
                check(std::nextafter(float(tie), INFINITY), single, operation);
            }
        }
    }
}
"""
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    code, binary = path / "round.cpp", path / "round"
    code.write_text(prefix + helper + callers + main)
    subprocess.run(
        [
            "c++",
            "-std=c++11",
            "-Wall",
            "-Wextra",
            "-Werror",
            str(code),
            "-o",
            str(binary),
        ],
        check=True,
    )
    subprocess.run([str(binary)], check=True)
print(
    "PASS: actual PPC round/floor/ceil double/float32 callers, subnormals, adjacent integers/ties, negative zero, NaN/overflow and preservation"
)
