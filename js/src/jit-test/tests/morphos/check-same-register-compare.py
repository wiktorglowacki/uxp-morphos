#!/usr/bin/env python3
"""Run the production PPC comparison emitter with identical input registers."""
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).resolve().parents[3] / 'jit/osxppc/CodeGenerator-ppc.cpp'
text = source.read_text()
start = text.index('void\nCodeGeneratorPPC::visitCompareAndBranch(')
method = text[start:text.index('\nbool\nCodeGeneratorPPC::generateOutOfLineCode(', start)]
prefix = r'''
#include <cassert>
#define ADBlock(message)
#define ispew(message) ((void)0)
enum JSOp { JSOP_EQ, JSOP_NE, JSOP_STRICTEQ, JSOP_STRICTNE,
            JSOP_LT, JSOP_LE, JSOP_GT, JSOP_GE };
struct Assembler { using Condition = JSOp; };
struct Block { Block* lir() { return this; } };
struct Register { int code; bool operator!=(Register r) const { return code != r.code; } };
struct LAllocation {
    enum Kind { Constant, General, Memory } kind;
    int code;
    bool isConstant() const { return kind == Constant; }
    bool isGeneralReg() const { return kind == General; }
};
struct Imm32 { explicit Imm32(int) {} };
Register ToRegister(const LAllocation* allocation) { return {allocation->code}; }
int ToInt32(const LAllocation*) { return 0; }
struct Address {};
Address ToAddress(const LAllocation*) { return {}; }
Assembler::Condition JSOpToCondition(int, JSOp op) { return op; }
struct Compare { int compareType() const { return 0; } };
struct LCompareAndBranch {
    LAllocation lhs = {LAllocation::General, 3}, rhs = {LAllocation::General, 3};
    JSOp op; Compare mir; Block yes, no;
    const LAllocation* left() { return &lhs; }
    const LAllocation* right() { return &rhs; }
    Compare* cmpMir() { return &mir; }
    JSOp jsop() { return op; }
    Block* ifTrue() { return &yes; }
    Block* ifFalse() { return &no; }
};
struct CodeGeneratorPPC {
    Block* next; Block* jumped = nullptr; int delegated = 0;
    bool isNextBlock(Block* block) const { return next == block; }
    void jumpToBlock(Block* block) { assert(!jumped); jumped = block; }
    template<class Right>
    void emitBranch(Register, Right, Assembler::Condition, Block*, Block*) { ++delegated; }
    void visitCompareAndBranch(LCompareAndBranch*);
};
'''
main = r'''
int main() {
    for (JSOp op : {JSOP_EQ, JSOP_NE, JSOP_STRICTEQ, JSOP_STRICTNE,
                    JSOP_LT, JSOP_LE, JSOP_GT, JSOP_GE}) {
        LCompareAndBranch instruction; instruction.op = op;
        bool expected = op == JSOP_EQ || op == JSOP_STRICTEQ || op == JSOP_LE || op == JSOP_GE;
        for (bool trueFallsThrough : {false, true}) {
            CodeGeneratorPPC generator;
            generator.next = trueFallsThrough ? &instruction.yes : &instruction.no;
            generator.visitCompareAndBranch(&instruction);
            assert(!generator.delegated);
            Block* selected = generator.jumped ? generator.jumped : generator.next;
            assert(selected == (expected ? &instruction.yes : &instruction.no));
        }
        for (auto kind : {LAllocation::Constant, LAllocation::Memory}) {
            instruction.rhs.kind = kind;
            CodeGeneratorPPC generator;
            generator.visitCompareAndBranch(&instruction);
            assert(generator.delegated == 1 && !generator.jumped);
        }
        instruction.rhs = {LAllocation::General, 4};
        CodeGeneratorPPC generator;
        generator.visitCompareAndBranch(&instruction);
        assert(generator.delegated == 1 && !generator.jumped);
    }
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    code, binary = path / 'compare.cpp', path / 'compare'
    code.write_text('#include <initializer_list>\n' + prefix + method + main)
    subprocess.run(['c++', '-std=c++11', '-Wall', '-Wextra', '-Werror', str(code),
                    '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print('PASS: actual PPC same-register branch emitter, all 8 operators and both fallthroughs')
