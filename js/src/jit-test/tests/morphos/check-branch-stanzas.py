#!/usr/bin/env python3
"""Compile the shipped branch, call and overflow emitters on the host and run them.

Nothing here is a model of the port: the bodies of `MacroAssemblerPPC::b()`,
`::bc()`, `::ma_checkOverflow()`, `::ma_addTestOverflow()`,
`::ma_subTestOverflow()`, `::ma_mul_branch_overflow()`, `::ma_callJit()`,
`MacroAssemblerPPCCompat::retn()`, `::toggledJump()`, `Assembler::bind()` (both
overloads), `::ToggleToCmp()`, `::computeConditionCode()` and the instruction
encoders they call are lifted out of the shipped sources verbatim and compiled
against a small stub layer.  A PowerPC interpreter then follows the emitted
words, so the test sees what the guest would execute.  Every enum value and
opcode the interpreter decodes is re-read from the headers and compared, so
drift in either direction fails here rather than silently in the guest.

Sections (`all` runs all of them):

  stanza    a bound label emits one word (|b| or |bc|), two for a conditional
            whose target is outside the 16-bit reach but inside 26 bits, and a
            forward branch is patched by bind() so control reaches the label --
            including the short-form rewrite that moves the branch to the head
            of its stanza;
  toggle    toggledJump() + ToggleToCmp() skip exactly one stanza;
  linkage   ma_callJit() leaves LR equal to the pushed return address, and
            retn() returns to that address;
  overflow  ma_checkOverflow() branches exactly when the addo./subfo./mullwo.
            before it overflowed, across the int32 boundary set and with a
            sticky XER, and it emulates mcrxr when the lane has none.

Usage: check-branch-stanzas.py [platform-root] [-v]
Host only (g++); nothing is deployed and no build of the port is required.
"""

import re
import subprocess
import sys
import tempfile
from pathlib import Path

verbose = "-v" in sys.argv
argv = [a for a in sys.argv[1:] if not a.startswith("-")]
platform = Path(argv[0]) if argv else Path(__file__).resolve().parents[5]
backend = platform / "js/src/jit/osxppc"

asm_h = (backend / "Assembler-ppc.h").read_text()
asm_c = (backend / "Assembler-ppc.cpp").read_text()
masm_c = (backend / "MacroAssembler-ppc.cpp").read_text()
arch_h = (backend / "Architecture-ppc.h").read_text()


def body(text, signature):
    """Lift `signature {...}` out of `text`, braces matched."""
    pattern = r"\s*".join(re.escape(w) for w in signature.split())
    # a trailing comment may sit between the signature and the body
    m = re.search(pattern + r"[^{;]*\{", text)
    assert m, "not found: %s" % signature
    opening = m.end() - 1
    depth = 1
    end = opening + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[m.start() : end] + "\n"


def block(text, opening, closing):
    start = text.index(opening)
    end = text.index(closing, start) + len(closing)
    return text[start:end] + "\n"


# --------------------------------------------------------------- source facts
def constant(name, text=asm_h):
    m = re.search(r"#define\s+%s\s+(-?\d+)\s*$" % name, text, re.M)
    if m:
        return int(m.group(1), 0)
    m = re.search(r"\b%s\s*=\s*(0x[0-9A-Fa-f]+)" % name, text)
    assert m, "missing opcode %s" % name
    return int(m.group(1), 0)


# The interpreter and the harness stubs hard-code these; fail if they move.
for pattern, where in (
    (r"LinkB\s*=\s*1\b", asm_h),
    (r"DontLinkB\s*=\s*0\b", asm_h),
    (r"LikelyB\s*=\s*1\b", asm_h),
    (r"NotLikelyB\s*=\s*0\b", asm_h),
    (r"AbsoluteBranch\s*=\s*2\b", asm_h),
    (r"RelativeBranch\s*=\s*0\b", asm_h),
    (r"NSOBit\s*=\s*0x34", asm_h),
    (r"SOBit\s*=\s*0x3c", asm_h),
    (r"GreaterThan\s*=\s*0x1c", asm_h),
    (r"ConditionXEROV\s*=\s*0x21c", asm_h),
    (r"ConditionOnlyXER\s*=\s*0x200", asm_h),
    (r"PPC_SPR\(ctr\)\s*<<\s*11", asm_h),
    (r"\bctr\s*=\s*9\b", arch_h),
    (r"\bxer\s*=\s*1\b", arch_h),
    (r"\blr_spr\s*=\s*8\b", arch_h),
    (r"\bcr0\s*=\s*0\b", arch_h),
):
    assert re.search(pattern, where), "source no longer says %s" % pattern

# ---------------------------------------------------------------- extraction
extract = "\n".join(
    [
        # instruction encoders: macro blocks whole, then one-liners
        block(asm_c, "#define DEF_ALU2(op)", "#undef DEF_ALU2"),
        block(asm_c, "#define DEF_BITALU2(op)", "#undef DEF_BITALU2"),
        block(asm_c, "#define DEF_BITALUI(op)", "#undef DEF_BITALUI"),
        block(asm_c, "#define DEF_ALUI_mscdfr(op)", "#undef DEF_ALUI_mscdfr"),
        body(
            asm_c,
            "uint32_t Assembler::computeConditionCode(Condition op, CRegisterID cr)",
        ),
        body(
            asm_c,
            "BufferOffset Assembler::b(JOffImm26 off, BranchAddressType bat, LinkBit lb)",
        ),
        body(
            asm_c,
            "BufferOffset Assembler::b(int32_t off, BranchAddressType bat, LinkBit lb)",
        ),
        body(
            asm_c,
            "BufferOffset Assembler::bc(int16_t off, uint32_t op, LikelyBit lkb, LinkBit lb)",
        ),
        body(asm_c, "BufferOffset Assembler::blr(LinkBit lb)"),
        body(asm_c, "BufferOffset Assembler::bctr(LinkBit lb)"),
        body(asm_c, "BufferOffset Assembler::x_nop()"),
        body(asm_c, "BufferOffset Assembler::x_trap()"),
        body(asm_c, "BufferOffset Assembler::x_lis(Register rd, int16_t im)"),
        body(asm_c, "BufferOffset Assembler::x_li(Register rd, int16_t im)"),
        body(asm_c, "BufferOffset Assembler::x_p_li32(Register rd, int32_t im)"),
        body(asm_c, "BufferOffset Assembler::x_li32(Register rd, int32_t im)"),
        body(asm_c, "BufferOffset Assembler::x_mtctr(Register ra)"),
        body(asm_c, "BufferOffset Assembler::mtspr(SPRegisterID spr, Register ra)"),
        body(asm_c, "BufferOffset Assembler::mfspr(Register rd, SPRegisterID spr)"),
        body(asm_c, "BufferOffset Assembler::mtcrf(uint32_t mask, Register rs)"),
        body(
            asm_c,
            "BufferOffset Assembler::rlwinm(Register rd, Register rs, uint8_t sh, uint8_t mb, uint8_t me)",
        ),
        body(asm_c, "BufferOffset Assembler::x_mcrxr(CRegisterID crt, Register temp)"),
        body(
            asm_c,
            "void Assembler::UpdateLisOriValue(Instruction *inst0, Instruction *inst1, uint32_t value)",
        ),
        body(
            asm_c,
            "void Assembler::WriteLisOriInstructions(Instruction *inst0, Instruction *inst1, Register reg, uint32_t value)",
        ),
        # the code under test
        body(asm_c, "void Assembler::bind(Label *label, BufferOffset boff)"),
        body(
            asm_c,
            "void Assembler::bind(InstImm *inst, uint32_t branch, uint32_t target)",
        ),
        body(asm_c, "void Assembler::ToggleToCmp(CodeLocationLabel inst_)"),
        body(masm_c, "void MacroAssemblerPPC::b(Label *l, bool is_call, bool pad)"),
        body(
            masm_c,
            "void MacroAssemblerPPC::bc(uint32_t rawcond, Label *l, LikelyBit lkb)",
        ),
        body(masm_c, "void MacroAssemblerPPC::ma_checkOverflow(Label *overflow)"),
        body(
            masm_c,
            "void MacroAssemblerPPC::ma_addTestOverflow(Register rd, Register rs, Register rt, Label *overflow)",
        ),
        body(
            masm_c,
            "void MacroAssemblerPPC::ma_subTestOverflow(Register rd, Register rs, Register rt, Label *overflow)",
        ),
        body(
            masm_c,
            "void MacroAssemblerPPC::ma_mul_branch_overflow(Register rd, Register rs, Register rt, Label *overflow)",
        ),
        body(masm_c, "void MacroAssemblerPPC::ma_callJit(const Register r)"),
    body(masm_c, "void MacroAssemblerPPC::bl(Label *l)"),
    body(masm_c, "void MacroAssemblerPPC::ma_callJitHalfPush(Label *label)"),
        body(masm_c, "void MacroAssemblerPPCCompat::retn(Imm32 n)"),
        body(masm_c, "CodeOffset MacroAssemblerPPCCompat::toggledJump(Label *label)"),
    ]
)


# The harness class declaration must list exactly the encoders the extracted
# macro blocks define, so generate the declarations from the extracted text.
def macro_instances(name):
    return re.findall(r"^\s*%s\((\w+)\)" % name, extract, re.M)


decls = []
for op in macro_instances("DEF_ALU2"):
    decls += [
        "BufferOffset %s(Register, Register, Register);" % op,
        "BufferOffset %s_rc(Register, Register, Register);" % op,
    ]
for op in macro_instances("DEF_BITALU2"):
    decls += [
        "BufferOffset %s(Register, Register, Register);" % op,
        "BufferOffset %s_rc(Register, Register, Register);" % op,
    ]
for op in macro_instances("DEF_BITALUI"):
    decls.append("BufferOffset %s(Register, Register, uint16_t);" % op)
for op in macro_instances("DEF_ALUI_mscdfr"):
    decls.append("BufferOffset %s(Register, Register, int16_t);" % op)
assert "addo" in decls[0] or "BufferOffset addo(" in " ".join(decls)


def pre_classes():
    """Immediates and the Condition enum, lifted from the header."""
    out = []
    for name in ("BOffImm16", "JOffImm26", "Imm16"):
        start = asm_h.index("class %s\n" % name)
        out.append(asm_h[start : asm_h.index("\n};", start) + 3])
    start = asm_h.index("enum Condition {")
    out.append(asm_h[start : asm_h.index("\n    };", start) + len("\n    };")])
    return "\n\n".join(out)


def post_classes():
    """Instruction and InstImm; they need Assembler::LinkBit, so they follow it."""
    start = asm_h.index("class Instruction\n")
    return asm_h[start : asm_h.index("}; // InstImm", start) + len("}; // InstImm")]


HARNESS = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define MOZ_ASSERT(x) do { if (!(x)) { fprintf(stderr, "assert %s:%d: %s\n", \
    __FILE__, __LINE__, #x); abort(); } } while (0)
#define MOZ_ASSERT_IF(c, x) MOZ_ASSERT(!(c) || (x))
#define MOZ_CRASH(x) do { fprintf(stderr, "crash %s:%d: %s\n", __FILE__, \
    __LINE__, x); abort(); } while (0)
#define MOZ_LIKELY(x) (x)
#define MOZ_UNLIKELY(x) (x)
#define ispew(x) do { } while (0)
#define JSPW(x, ...) return writeInst(x)
#define JSPWS(x, y) return writeInst(x)
#define PPC_SPR(x) (((int)x>>5) | ((int)x & 31)<<5)
#define _RD uint32_t(rd.code())
#define _RS uint32_t(rs.code())
#define _RA uint32_t(ra.code())
#define _RB uint32_t(rb.code())
#define INT16_MIN (-32768)
#define INT16_MAX 32767
#define UINT16_MAX 65535
// DEBUG is left undefined for the release lanes and defined (=1) for the
// debug variant; the port has #if defined(DEBUG) blocks, not #if DEBUG, in
// x_mcrxr() and ma_checkOverflow().
static int jitSpewSink;
#define JitSpew(...) (void)jitSpewSink

@@OPCODES@@

struct PPCOpcodes {
    uint32_t v;
    constexpr PPCOpcodes(uint32_t x) : v(x) {}
    constexpr operator uint32_t() const { return v; }
};

struct Register {
    unsigned id;
    constexpr unsigned code() const { return id; }
};
constexpr Register r0 = {0}, r1 = {1}, r3 = {3}, r11 = {11}, r12 = {12};
struct Imm32 {
    int32_t value;
    Imm32() : value(0) {}
    Imm32(int32_t v) : value(v) {}
    Imm32(uint32_t v) : value(int32_t(v)) {}
};
enum SPRegisterID { xer = 1, lr_spr = 8, ctr = 9 };
enum CRegisterID { cr0 = 0, cr1, cr2, cr3, cr4, cr5, cr6, cr7, invalid_creg };

struct Instruction;
struct InstImm;
struct Label;
struct BufferOffset;

struct LabelBase {
    static const int32_t INVALID_OFFSET = 0xC0000000;
};
struct AutoFlushICache {
    static void flush(uintptr_t, size_t) {}
    static void setRange(uintptr_t, size_t) {}
};
struct FakeCodeBuffer {
    void ensureSpace(size_t) {}
    BufferOffset nextOffset() const;
};

struct BufferOffset {
    int32_t off;
    constexpr BufferOffset() : off(-1) {}
    constexpr explicit BufferOffset(int32_t o) : off(o) {}
    BufferOffset(const Label *label);          // defined once Label is complete
    bool assigned() const { return off >= 0; }
    uint32_t getOffset() const { return uint32_t(off); }
};


struct Label {
    int32_t head; bool isBound; int32_t boundOff;
    Label() : head(-1), isBound(false), boundOff(0) {}
    bool used() const { return head >= 0; }
    bool bound() const { return isBound; }
    int32_t offset() const { return head; }
    void use(int32_t off) { head = off; }
    void bind(int32_t off) { head = off; boundOff = off; isBound = true; }
    operator BufferOffset() const { return BufferOffset(head); }
};

inline BufferOffset::BufferOffset(const Label *label) : off(label->offset()) {}

struct CodeLabel {
    int id; Label tgt;
    static int counter;
    CodeLabel() : id(counter++) {}
    BufferOffset patchAt() const { return BufferOffset(-100 - id); }
    Label *target() { return &tgt; }
};
int CodeLabel::counter = 0;

struct CodeOffset {
    uint32_t o;
    explicit CodeOffset(uint32_t off) : o(off) {}
    uint32_t offset() const { return o; }
};
struct CodeLocationLabel {
    uint32_t *p;
    explicit CodeLocationLabel(uint32_t *q) : p(q) {}
    uint8_t *raw() const { return (uint8_t *)p; }
};
struct Fixup { uint32_t site; int id; };

@@PRE@@

struct Assembler {
    enum LinkBit { DontLinkB = 0, LinkB = 1 };
    enum LikelyBit { NotLikelyB = 0, LikelyB = 1 };
    enum BranchAddressType { RelativeBranch = 0, AbsoluteBranch = 2 };

    std::vector<uint32_t> code;
    std::vector<uint32_t> longJumps;
    std::vector<Fixup> fixups;
    bool outOfMemory = false;
    bool sawMcrxr = false;

    static int fixupSink;
    FakeCodeBuffer m_buffer;

    bool oom() const { return outOfMemory; }
    BufferOffset nextOffset() const { return BufferOffset(int32_t(code.size() * 4)); }
    friend BufferOffset FakeCodeBuffer::nextOffset() const;
    BufferOffset writeInst(uint32_t x) {
        if ((x >> 26) == 31 && ((x >> 1) & 0x3ff) == 512) sawMcrxr = true;
        BufferOffset at(int32_t(code.size() * 4));
        code.push_back(x);
        return at;
    }
    void addLongJump(BufferOffset b) { longJumps.push_back(b.getOffset()); }
    Instruction *editSrc(BufferOffset b);

    uint32_t computeConditionCode(Condition op, CRegisterID cr);
    BufferOffset x_nop();
    BufferOffset x_trap();
    BufferOffset x_lis(Register rd, int16_t im);
    BufferOffset x_li(Register rd, int16_t im);
    BufferOffset x_p_li32(Register rd, int32_t im);
    BufferOffset x_li32(Register rd, int32_t im);
    BufferOffset x_mtctr(Register ra);
    BufferOffset x_mtlr(Register ra) { return mtspr(lr_spr, ra); }
    BufferOffset x_mcrxr(CRegisterID crt, Register temp = r12);
    BufferOffset mtspr(SPRegisterID spr, Register ra);
    BufferOffset mfspr(Register rd, SPRegisterID spr);
    BufferOffset mtcrf(uint32_t mask, Register rs);
    BufferOffset rlwinm(Register rd, Register rs, uint8_t sh, uint8_t mb, uint8_t me);
    BufferOffset b(JOffImm26 off, BranchAddressType bat, LinkBit lb);
    BufferOffset b(int32_t off, BranchAddressType bat, LinkBit lb);
    BufferOffset bc(int16_t off, uint32_t op, LikelyBit lkb = NotLikelyB,
                    LinkBit lb = DontLinkB);
    BufferOffset blr(LinkBit lb = DontLinkB);
    BufferOffset bctr(LinkBit lb = DontLinkB);

    static void UpdateLisOriValue(Instruction *inst0, Instruction *inst1, uint32_t value);
    static void WriteLisOriInstructions(Instruction *inst, Instruction *inst1,
                                       Register reg, uint32_t value);
    static void ToggleToCmp(CodeLocationLabel inst_);

    void bind(Label *label, BufferOffset boff = BufferOffset());
    void bind(InstImm *inst, uint32_t branch, uint32_t target);

    // CodeLabel literal: always the two-word lis/ori pair, so the harness can
    // fix it up in place, as executableCopy() would.
    void ma_li32(Register rd, BufferOffset patchSite) {
        int id = -100 - patchSite.off;
        BufferOffset site = nextOffset();
        x_p_li32(rd, 0);
        fixups.push_back(Fixup{site.getOffset(), id});
    }
    void addCodeLabel(CodeLabel &cl) {
        for (Fixup &f : fixups)
            if (f.id == cl.id)
                UpdateLisOriValue((Instruction *)(code.data() + f.site / 4),
                                  (Instruction *)(code.data() + f.site / 4 + 1),
                                  nextOffset().getOffset());
    }
    void stwu(Register rs, Register ra, int16_t off) {
        code.push_back(0x94000000u | rs.code() << 21 | ra.code() << 16 | uint16_t(off));
    }
    void lwz(Register rd, Register ra, int16_t off) {
        code.push_back(0x80000000u | rd.code() << 21 | ra.code() << 16 | uint16_t(off));
    }

@@DECLS@@
};

@@POST@@

struct Machine {
    uint32_t r[32];
    uint32_t ctr, lr;
    bool so, ov, ca;
    uint32_t cr[8];
    std::vector<uint32_t> mem;
    Machine() : ctr(0), lr(0), so(false), ov(false), ca(false) {
        memset(r, 0, sizeof(r));
        memset(cr, 0, sizeof(cr));
        mem.assign(4096, 0);
        r[1] = 8192;   // stack pointer, growing down into mem
    }
    bool crbit(unsigned bi) const { return (cr[bi / 4] >> (3 - bi % 4)) & 1; }
    void setcr(int f, int32_t v) {
        cr[f] = (v < 0 ? 8u : 0u) | (v > 0 ? 4u : 0u) | (v == 0 ? 2u : 0u) |
                (so ? 1u : 0u);
    }
};

Instruction *Assembler::editSrc(BufferOffset b) {
    return (Instruction *)(code.data() + b.getOffset() / 4);
}

class MacroAssemblerPPC : public Assembler {
  public:
    void b(Label *l, bool is_call = false, bool pad = false);
    void bc(uint32_t rawcond, Label *l, LikelyBit lkb = NotLikelyB);
    void bc(Condition cond, Label *l, CRegisterID cr = cr0) {
        bc(computeConditionCode(cond, cr), l);
    }
    void ma_checkOverflow(Label *overflow);
    void ma_addTestOverflow(Register rd, Register rs, Register rt, Label *overflow);
    void ma_subTestOverflow(Register rd, Register rs, Register rt, Label *overflow);
    void ma_mul_branch_overflow(Register rd, Register rs, Register rt, Label *overflow);
    void ma_callJit(const Register r);
    void ma_callJitHalfPush(Label *label);
    void bl(Label *l);
};

class MacroAssemblerPPCCompat : public MacroAssemblerPPC {
  public:
    void retn(Imm32 n);
    CodeOffset toggledJump(Label *label);
};

static const Register tempRegister = r0;
static const Register addressTempRegister = r12;
static const Register stackPointerRegister = r1;
static const Register lr = {100};

@@EXTRACT@@

// ------------------------------------------------------------------ runtime
static uint32_t sx(uint32_t v, int bits) {
    uint32_t m = 1u << (bits - 1);
    return (v ^ m) - m;
}

// Follows the emitted words.  Returns the word index reached (stopAt, or the
// trap it executed as -1) and counts the instructions executed.
static int run(Machine &m, const std::vector<uint32_t> &code, size_t pc, size_t stopAt,
               int *executed = nullptr, int limit = 400000) {
    int steps = 0;
    for (int e = 0; ; e++) {
        if (pc == stopAt) { if (executed) *executed = e; return int(pc); }
        if (pc >= code.size()) MOZ_CRASH("ran off the end");
        if (++steps > limit) MOZ_CRASH("runaway");
        uint32_t w = code[pc];
        if (w == PPC_nop) { pc++; continue; }
        if (w == PPC_trap) { if (executed) *executed = e; return -1; }
        switch (w >> 26) {
          case 18: { // b / bl
            int32_t d = int32_t(sx(w & 0x03fffffc, 26));
            size_t npc = ((w >> 1) & 1) ? d / 4 : pc + d / 4;
            if (w & 1) m.lr = uint32_t((pc + 1) * 4);
            pc = npc;
            break;
          }
          case 16: { // bc / bcl
            // BO bit 0 is the static-prediction hint, not part of the test.
            unsigned bo = ((w >> 21) & 0x1f) & ~1u, bi = (w >> 16) & 0x1f;
            bool taken = (bo == 20) ? true : (bo == 12 ? m.crbit(bi) : !m.crbit(bi));
            int32_t d = int32_t(sx(w & 0xfffc, 16));
            size_t npc = taken ? (((w >> 1) & 1) ? d / 4 : pc + d / 4) : pc + 1;
            if (w & 1) m.lr = uint32_t((pc + 1) * 4);
            pc = npc;
            break;
          }
          case 15: { // addis
            unsigned rd = (w >> 21) & 31, ra = (w >> 16) & 31;
            int32_t base = ra ? int32_t(m.r[ra]) : 0;
            m.r[rd] = uint32_t(base + (int16_t(w & 0xffff) << 16));
            pc++;
            break;
          }
          case 14: { // addi
            unsigned rd = (w >> 21) & 31, ra = (w >> 16) & 31;
            int32_t base = ra ? int32_t(m.r[ra]) : 0;
            m.r[rd] = uint32_t(base + int16_t(w & 0xffff));
            pc++;
            break;
          }
          case 24: { // ori
            unsigned ra = (w >> 21) & 31, rs = (w >> 16) & 31;
            m.r[ra] = m.r[rs] | (w & 0xffff);
            pc++;
            break;
          }
          case 28: { // andi.
            unsigned ra = (w >> 21) & 31, rs = (w >> 16) & 31;
            m.r[ra] = m.r[rs] & (w & 0xffff);
            m.setcr(0, int32_t(m.r[ra]));
            pc++;
            break;
          }
          case 11: { // cmpwi
            unsigned f = (w >> 23) & 7;
            int32_t a = int32_t(m.r[(w >> 16) & 31]), b = int16_t(w & 0xffff);
            m.cr[f] = (a < b ? 8u : 0u) | (a > b ? 4u : 0u) |
                      (a == b ? 2u : 0u) | (m.so ? 1u : 0u);
            pc++;
            break;
          }
          case 21: { // rlwinm
            unsigned rs = (w >> 21) & 31, ra = (w >> 16) & 31;
            unsigned sh = (w >> 11) & 31, mb = (w >> 6) & 31, me = (w >> 1) & 31;
            uint32_t v = m.r[rs];
            v = (v << sh) | (sh ? (v >> (32 - sh)) : 0);
            uint32_t mask = 0;
            for (unsigned i = mb; ; i = (i + 1) % 32) {
                mask |= 1u << (31 - i);
                if (i == me) break;
            }
            m.r[ra] = v & mask;
            if (w & 1) m.setcr(0, int32_t(m.r[ra]));
            pc++;
            break;
          }
          case 31: {
            unsigned xo = (w >> 1) & 0x3ff;
            unsigned rd = (w >> 21) & 31, ra = (w >> 16) & 31, rb = (w >> 11) & 31;
            // XO-form: bits 1..9 are the opcode and bit 10 is OE.  X-form: all
            // ten bits are the opcode.  So dispatch on the low nine and read
            // OE from bit 10 only for the ops that have it.
            unsigned base = xo & 0x1ff;
            bool oe = (xo & 0x200) != 0, rc = w & 1;
            if (base == 266 || base == 40) {       // add(o) / subf(o)
                int64_t a = int32_t(m.r[ra]), b = int32_t(m.r[rb]);
                int64_t res = (base == 266) ? a + b : b - a;
                m.r[rd] = uint32_t(res);
                if (oe && res != int64_t(int32_t(uint32_t(res)))) m.ov = m.so = true;
                if (rc) m.setcr(0, int32_t(m.r[rd]));
            } else if (base == 235) {                // mullw(o)
                int64_t res = int64_t(int32_t(m.r[ra])) * int64_t(int32_t(m.r[rb]));
                m.r[rd] = uint32_t(res);
                if (oe && res != int64_t(int32_t(uint32_t(res)))) m.ov = m.so = true;
                if (rc) m.setcr(0, int32_t(m.r[rd]));
            } else if (xo == 75) {                 // mulhw
                int64_t res = int64_t(int32_t(m.r[ra])) * int64_t(int32_t(m.r[rb]));
                m.r[rd] = uint32_t(res >> 32);
            } else if (base == 491) {                // divw(o)
                int32_t a = int32_t(m.r[ra]), b = int32_t(m.r[rb]);
                if (b == 0 || (a == INT32_MIN && b == -1)) {
                    if (oe) m.ov = m.so = true;
                    m.r[rd] = (b == -1) ? uint32_t(a) : 0;
                } else {
                    m.r[rd] = uint32_t(a / b);
                }
                if (rc) m.setcr(0, int32_t(m.r[rd]));
            } else if (xo == 824) {                // srawi
                int32_t v = int32_t(m.r[ra]) >> ((w >> 11) & 31);
                m.r[ra] = uint32_t(v);
                if (w & 1) m.setcr(0, v);
            } else if (xo == 28) {                 // and / and.
                m.r[ra] &= m.r[rb];
                if (rc) m.setcr(0, int32_t(m.r[ra]));
            } else if (xo == 316) {                // xor / xor.
                m.r[ra] ^= m.r[rb];
                if (rc) m.setcr(0, int32_t(m.r[ra]));
            } else if (xo == 444) {                // or / or.
                m.r[ra] |= m.r[rb];
                if (rc) m.setcr(0, int32_t(m.r[ra]));
            } else if (xo == 0) {                  // cmpw
                unsigned f = (w >> 23) & 7;
                int32_t a = int32_t(m.r[ra]), b = int32_t(m.r[rb]);
                m.cr[f] = (a < b ? 8u : 0u) | (a > b ? 4u : 0u) |
                          (a == b ? 2u : 0u) | (m.so ? 1u : 0u);
            } else if (xo == 467) {                // mtspr: SPR,RS
                // the SPR field is 10 bits at 11..20 and PPC_SPR() swaps the halves
                unsigned field = (((w >> 16) & 31) << 5) | ((w >> 11) & 31);
                unsigned spr = (field >> 5) | ((field & 31) << 5);
                unsigned rs = (w >> 21) & 31;
                if (spr == ctr) m.ctr = m.r[rs];
                else if (spr == lr_spr) m.lr = m.r[rs];
                else if (spr == xer) {
                    m.so = (m.r[rs] >> 31) & 1;
                    m.ov = (m.r[rs] >> 30) & 1;
                    m.ca = (m.r[rs] >> 29) & 1;
                } else MOZ_CRASH("mtspr: other SPR");
            } else if (xo == 339) {                // mfspr: RT,SPR
                unsigned field = (((w >> 16) & 31) << 5) | ((w >> 11) & 31);
                unsigned spr = (field >> 5) | ((field & 31) << 5);
                if (spr == xer)
                    m.r[rd] = (m.so ? 0x80000000u : 0) | (m.ov ? 0x40000000u : 0) |
                              (m.ca ? 0x20000000u : 0);
                else if (spr == ctr) m.r[rd] = m.ctr;
                else if (spr == lr_spr) m.r[rd] = m.lr;
                else MOZ_CRASH("mfspr: other SPR");
            } else if (xo == 512) {                // mcrxr (opcode 31, XO 512)
                unsigned f = (w >> 23) & 7;
                m.cr[f] = (m.so ? 8u : 0u) | (m.ov ? 4u : 0u) | (m.ca ? 2u : 0u);
                m.so = m.ov = m.ca = false;
            } else if (xo == 144) {                // mtcrf
                unsigned mask = (w >> 12) & 0xff, rs = (w >> 21) & 31;
                for (unsigned f = 0; f < 8; f++)
                    if (mask & (0x80 >> f)) m.cr[f] = (m.r[rs] >> (28 - 4 * f)) & 0xf;
            } else MOZ_CRASH("unsupported opcode-31 XO");
            pc++;
            break;
          }
          case 19: {
            unsigned xo = (w >> 1) & 0x3ff;
            if (xo == 16 || xo == 528) {           // bclr / bcctr
                unsigned bo = ((w >> 21) & 0x1f) & ~1u, bi = (w >> 16) & 0x1f;
                bool taken = (bo == 20) ? true : (bo == 12 ? m.crbit(bi) : !m.crbit(bi));
                size_t target = size_t(xo == 16 ? m.lr : m.ctr) / 4;
                if (w & 1) m.lr = uint32_t((pc + 1) * 4);
                pc = taken ? target : pc + 1;
            } else MOZ_CRASH("unsupported opcode-19 XO");
            break;
          }
          case 36: case 37: {                      // stw / stwu
            unsigned rs = (w >> 21) & 31, ra = (w >> 16) & 31;
            int32_t ea = int32_t(m.r[ra]) + int16_t(w & 0xffff);
            if ((w >> 26) == 37) m.r[ra] = uint32_t(ea);
            if (ea < 0 || size_t(ea) / 4 >= m.mem.size()) MOZ_CRASH("store out of range");
            m.mem[size_t(ea) / 4] = m.r[rs];
            pc++;
            break;
          }
          case 32: {                               // lwz
            unsigned rd = (w >> 21) & 31, ra = (w >> 16) & 31;
            int32_t ea = int32_t(m.r[ra]) + int16_t(w & 0xffff);
            if (ea < 0 || size_t(ea) / 4 >= m.mem.size()) MOZ_CRASH("load out of range");
            m.r[rd] = m.mem[size_t(ea) / 4];
            pc++;
            break;
          }
          default:
            MOZ_CRASH("unsupported opcode");
        }
    }
}

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static uint32_t bo_of(uint32_t w) { return (w >> 21) & 0x1f; }
static uint32_t bi_of(uint32_t w) { return (w >> 16) & 0x1f; }
static int32_t boff_of(uint32_t w) { return int32_t(sx(w & 0xfffc, 16)) / 4; }
static int32_t joff_of(uint32_t w) { return int32_t(sx(w & 0x03fffffc, 26)) / 4; }
static uint32_t xo31_of(uint32_t w) { return (w >> 1) & 0x3ff; }

// ----------------------------------------------------------------- the tests
// A bound label costs one word, and that word reaches it.
static void stanza_bound() {
    MacroAssemblerPPC masm;
    Label back;
    masm.bind(&back);           // word 0
    masm.x_nop();               // word 0
    masm.b(&back);              // word 1, and nothing else
    CHECK(masm.code.size() == 2);
    CHECK((masm.code[1] >> 26) == 18);
    CHECK(joff_of(masm.code[1]) == -1);
    Machine m0;
    CHECK(run(m0, masm.code, 1, 0) == 0);

    MacroAssemblerPPC c;
    Label t;
    c.bind(&t);
    c.x_nop();
    c.bc(NSOBit, &t);
    CHECK(c.code.size() == 2);             // one bc, no padding
    CHECK((c.code[1] >> 26) == 16);
    CHECK(boff_of(c.code[1]) == -1);
    CHECK(bi_of(c.code[1]) == 3);          // NSOBit is CR0[SO]
    CHECK((bo_of(c.code[1]) & 0xe) == 4);  // branch if the bit is clear
}

// A bound label past the 16-bit reach but inside 26 bits: bc !cond,+8 ; b.
static void stanza_near() {
    const int kPad = 9000;                  // 36 KB
    for (int so = 0; so < 2; so++) {
        MacroAssemblerPPC masm;
        Label back, exit;
        masm.bind(&back);
        masm.b(&exit);                      // word 0: leaves the loop
        for (int i = 0; i < kPad; i++) masm.x_nop();
        size_t site = masm.code.size();
        masm.bc(NSOBit, &back);
        CHECK(masm.code.size() - site == 2);
        uint32_t bcw = masm.code[site], bw = masm.code[site + 1];
        CHECK((bcw >> 26) == 16);
        CHECK((bw >> 26) == 18);
        CHECK(boff_of(bcw) == 2);           // hops over the b
        CHECK(joff_of(bw) == -int32_t(site + 1));
        CHECK((bo_of(bcw) & 0xe) == 12);    // inverted: branch if SO set
        masm.x_nop();
        size_t exitAt = masm.code.size();
        masm.bind(&exit);
        masm.x_nop();
        Machine m;
        m.so = so != 0;
        int landed = run(m, masm.code, site, exitAt);
        CHECK(landed == int(exitAt));
    }
}

// A forward branch is a stanza that bind() patches; both shapes must arrive,
// and the short rewrite must put the branch at the head of the stanza.
static void stanza_forward() {
    for (int shape = 0; shape < 2; shape++) {
        for (int so = 0; so < 2; so++) {
            MacroAssemblerPPC masm;
            Label fwd;
            if (shape == 0) masm.b(&fwd); else masm.bc(NSOBit, &fwd);
            size_t stanza = masm.code.size();
            CHECK(stanza == (shape == 0 ? 4u : 5u));
            masm.x_nop();
            masm.x_nop();
            size_t target = masm.code.size();
            masm.bind(&fwd);
            CHECK(masm.code.size() == target);       // bind added nothing
            CHECK((masm.code[0] >> 26) == (shape == 0 ? 18u : 16u));
            for (size_t i = 1; i < stanza; i++) CHECK(masm.code[i] == PPC_nop);
            Machine m;
            m.so = so != 0;
            int landed = run(m, masm.code, 0, target);
            CHECK(landed == int(target));
        }
    }
    // bind() keeps its four-word stanza for a target past 32 KB: a plain b in
    // the last word, three dead nops before it.
    {
        MacroAssemblerPPC masm;
        Label far;
        masm.b(&far);
        CHECK(masm.code.size() == 4);
        for (int i = 0; i < 9000; i++) masm.x_nop();
        size_t target = masm.code.size();
        masm.bind(&far);
        // bind() shortens to a 26-bit b and moves it to the head of the stanza,
        // so a forward branch that far costs one word when taken.
        CHECK((masm.code[0] >> 26) == 18);
        CHECK(joff_of(masm.code[0]) == int32_t(target));
        for (size_t i = 1; i < 4; i++) CHECK(masm.code[i] == PPC_nop);
        Machine m;
        CHECK(run(m, masm.code, 0, target) == int(target));
    }
    // Past 26 bits there is nothing to shorten to: addis/ori/mtctr/bcctr.
    {
        MacroAssemblerPPC masm;
        Label far;
        masm.b(&far);
        masm.code.resize(9u * 1024 * 1024);     // 36 MB, outside 26 bits
        masm.bind(&far);
        CHECK((masm.code[0] >> 26) == 15);              // addis
        CHECK((masm.code[1] >> 26) == 24);              // ori
        CHECK(xo31_of(masm.code[2]) == 467);            // mtspr
        CHECK(((masm.code[3] >> 1) & 0x3ff) == 528);    // bcctr
    }
}

static void toggle_jump() {
    MacroAssemblerPPCCompat masm;
    Label back;
    masm.x_nop();                 // 0
    masm.bind(&back);             // 1
    masm.x_nop();                 // 2
    masm.x_nop();                 // 3
    CodeOffset co = masm.toggledJump(&back);
    size_t site = co.offset() / 4;
    CHECK(site == 3);
    CHECK(masm.code.size() == 8);                 // nop + padded stanza
    CHECK(masm.code[site] == PPC_nop);
    CHECK((masm.code[7] >> 26) == 18);            // the branch is the last word
    CHECK(joff_of(masm.code[7]) == 1 - 7);
    Assembler::ToggleToCmp(CodeLocationLabel(&masm.code[site]));
    CHECK((masm.code[site] >> 26) == 18);
    CHECK(joff_of(masm.code[site]) == 5);          // 20 bytes: the whole stanza
    Machine m;
    int landed = run(m, masm.code, site, site + 5);
    CHECK(landed == int(site + 5));
}

// ma_callJit() leaves LR == the pushed return address; retn() returns to it.
static void linkage() {
    MacroAssemblerPPCCompat masm;
    Label done, callee;
    masm.ma_callJit(r11);
    size_t ret = masm.code.size();
    masm.x_nop();
    masm.b(&done);
    size_t calleeAt = masm.code.size();
    masm.bind(&callee);
    masm.retn(Imm32(4));
    masm.bind(&done);
    masm.x_trap();

    Machine m;
    m.r[11] = uint32_t(calleeAt * 4);
    int atCallee = run(m, masm.code, 0, calleeAt);
    CHECK(atCallee == int(calleeAt));
    CHECK(m.lr == uint32_t(ret * 4));              // bctrl: LR is the return point
    CHECK(m.mem[size_t(m.r[1]) / 4] == m.lr);      // and the same value was pushed
    CHECK(m.r[1] == 8192 - 4);
    int landed = run(m, masm.code, calleeAt, ret);
    CHECK(landed == int(ret));
    CHECK(m.r[1] == 8192);                         // frame popped
}

// A forward call -- ma_callJitHalfPush(Label *), which is what
// BaselineCompiler's postBarrierSlot_ and genStart calls use -- pushes the
// return address and then branches.  The branch must not be moved to the head
// of its stanza by bind(), because a link bit makes LR observable: it has to
// stay equal to the address that was pushed.
static void linkage_forward(int padWords) {
    MacroAssemblerPPCCompat masm;
    Label callee, done;
    masm.ma_callJitHalfPush(&callee);
    size_t ret = masm.code.size();
    masm.x_nop();
    masm.b(&done);
    for (int i = 0; i < padWords; i++) masm.x_nop();
    size_t calleeAt = masm.code.size();
    masm.bind(&callee);
    masm.retn(Imm32(4));
    masm.bind(&done);
    masm.x_trap();
    // The call is lis/ori/stwu followed by the four-word stanza, and the branch
    // must still be in the last word of it: nops first, bl last.
    for (size_t i = 3; i < 6; i++) CHECK(masm.code[i] == PPC_nop);
    size_t branchAt = 6;
    CHECK((masm.code[branchAt] >> 26) == 18);
    CHECK(masm.code[branchAt] & 1);                 // bl, not b
    CHECK(joff_of(masm.code[branchAt]) == int32_t(calleeAt) - int32_t(branchAt));
    Machine m;
    int atCallee = run(m, masm.code, 0, calleeAt);
    CHECK(atCallee == int(calleeAt));
    CHECK(m.lr == uint32_t(ret * 4));                // LR is the pushed address
    CHECK(m.mem[size_t(m.r[1]) / 4] == m.lr);
    int landed = run(m, masm.code, calleeAt, ret);
    CHECK(landed == int(ret));
}

static int64_t wrap32(int64_t v) { return int64_t(int32_t(uint32_t(v))); }

static void overflow() {
    static const int32_t edges[] = {0, 1, -1, 2, -2, 3, -3, 46340, -46340, 46341,
                                    -46341, 65535, 65536, INT32_MAX, INT32_MAX - 1,
                                    INT32_MIN, INT32_MIN + 1, 0x40000000, -0x40000000};
    const int n = int(sizeof(edges) / sizeof(edges[0]));
    int staleFalse = 0, fastPath = 0;
    for (int shape = 0; shape < 3; shape++) {       // 0 add, 1 sub, 2 mul
        for (int i = 0; i < n; i++) {
            for (int j = 0; j < n; j++) {
                for (int sticky = 0; sticky < 3; sticky++) {
                    int32_t a = edges[i], b = edges[j];
                    MacroAssemblerPPC masm;
                    Label ovf, done;
                    // r11 = a, r12 = b; the helper API is rd = rs op rt.
                    if (shape == 0) masm.ma_addTestOverflow(r3, r11, r12, &ovf);
                    else if (shape == 1) masm.ma_subTestOverflow(r3, r11, r12, &ovf);
                    else masm.ma_mul_branch_overflow(r3, r11, r12, &ovf);
                    masm.b(&done);
                    masm.bind(&ovf);
                    masm.x_trap();
                    size_t doneAt = masm.code.size();
                    masm.bind(&done);
                    masm.x_nop();
                    Machine m;
                    m.r[11] = uint32_t(a);
                    m.r[12] = uint32_t(b);
                    // 0 clean XER, 1 sticky SO, 2 sticky SO and OV (only
                    // reachable from OE=1 arithmetic outside the JIT)
                    m.so = sticky >= 1;
                    m.ov = sticky >= 2;
                    int64_t exact = shape == 0 ? int64_t(a) + int64_t(b)
                                  : shape == 1 ? int64_t(a) - int64_t(b)
                                               : int64_t(a) * int64_t(b);
                    bool want = exact != wrap32(exact);
                    int executed = 0;
                    int landed = run(m, masm.code, 0, doneAt, &executed);
                    bool taken = landed == -1;
                    if (sticky == 1) {
                        CHECK(taken == want);           // sticky SO alone is safe
                    } else if (sticky == 2) {
                        if (taken != want) staleFalse++;
                        CHECK(!m.ov && !m.so);          // the cold path cleared XER
                    } else {
                        CHECK(taken == want);
                        if (shape == 0) fastPath = executed;
                    }
                }
            }
        }
    }
#if defined(JS_CODEGEN_PPC_NO_MCRXR)
    // The e5500 lane must not emit mcrxr at all.
    MacroAssemblerPPC probe;
    Label p;
    probe.addo_rc(r3, r11, r12);
    probe.ma_checkOverflow(&p);
    probe.bind(&p);
    CHECK(!probe.sawMcrxr);
#endif
    printf("checked %d add/sub/mul shapes; fast path %d instructions; "
           "%d stale-OV false branches\n",
           int(int64_t(3) * n * n * 3), fastPath, staleFalse);
#if defined(DEBUG)
    // The debug lane keeps the single-stanza mcrxr emulation, so there is no
    // fast path to measure here.
    CHECK(fastPath > 3);
#else
    // arithmetic + skip branch + the scaffolding b.  The old sequence ran the
    // arithmetic, five words of mcrxr/emulation, and the branch.
    CHECK(fastPath == 3);
#endif
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "all";
    if (!strcmp(what, "all") || !strcmp(what, "stanza")) {
        stanza_bound();
        stanza_near();
        stanza_forward();
        toggle_jump();
    }
    if (!strcmp(what, "all") || !strcmp(what, "linkage")) {
        linkage();
        linkage_forward(0);      // in 16-bit reach
        linkage_forward(9000);   // 26-bit path

    }
    if (!strcmp(what, "all") || !strcmp(what, "overflow")) overflow();
    if (failures) { fprintf(stderr, "%d failure(s)\n", failures); return 1; }
    printf("ok\n");
    return 0;
}
"""

# Names the extracted text spells out, plus the ones the encoder macros paste
# together as PPC_##op.
needed = set(re.findall(r"\bPPC_[A-Za-z0-9_]+\b",
                        extract + pre_classes() + post_classes())) - {"PPC_SPR"}
for macro in ("DEF_ALU2", "DEF_BITALU2", "DEF_BITALUI", "DEF_ALUI_mscdfr"):
    needed.update("PPC_" + op for op in macro_instances(macro))
needed = sorted(needed)
OPCODES = {name: constant(name) for name in needed if name != "PPC_nop"}
assert re.search(r"PPC_nop\s*=\s*PPC_ori", asm_h), "PPC_nop is no longer PPC_ori"
OPCODES["PPC_nop"] = OPCODES["PPC_ori"]
assert "PPC_nop" in OPCODES and "PPC_trap" in OPCODES and "PPC_bc" in OPCODES

HARNESS = (
    HARNESS.replace(
        "@@OPCODES@@",
        "\n".join(
            "constexpr uint32_t %s = %s;" % (k, hex(v))
            for k, v in sorted(OPCODES.items())
        ),
    )
    .replace("@@DECLS@@", "\n    ".join(decls))
    .replace("@@PRE@@", pre_classes())
    .replace("@@POST@@", post_classes())
    .replace("@@EXTRACT@@", extract)
)

with tempfile.TemporaryDirectory(prefix="branch-stanzas-") as tmp:
    src = Path(tmp) / "harness.cpp"
    src.write_text(HARNESS)
    if verbose:
        print("harness: %d bytes, %d lines" % (len(HARNESS), HARNESS.count("\n")))
    variants = [
        ("g4 (native mcrxr)", []),
        ("e5500 (JS_CODEGEN_PPC_NO_MCRXR)", ["-DJS_CODEGEN_PPC_NO_MCRXR"]),
        ("debug (emulated mcrxr)", ["-DDEBUG=1"]),
    ]
    for label, flags in variants:
        exe = Path(tmp) / ("harness-%d" % len(flags))
        cmd = (
            ["g++", "-std=c++11", "-O1", "-w", "-fno-strict-aliasing"]
            + flags
            + ["-o", str(exe), str(src)]
        )
        built = subprocess.run(cmd, capture_output=True, text=True)
        if built.returncode:
            sys.stderr.write(built.stderr)
            sys.exit("compile failed: %s" % label)
        for section in ("stanza", "linkage", "overflow"):
            one = subprocess.run([str(exe), section], capture_output=True, text=True)
            if one.returncode:
                sys.stderr.write("section %s: %s\n" % (section, one.stderr))
                sys.exit(1)
        runit = subprocess.run([str(exe), "all"], capture_output=True, text=True)
        out = (runit.stdout + runit.stderr).strip()
        print(
            "%s %-34s %s"
            % (
                "PASS" if runit.returncode == 0 else "FAIL",
                label,
                ([l for l in out.splitlines() if l.startswith("checked ")] or
                 out.splitlines())[-1] if out else "",
            )
        )
        if runit.returncode:
            sys.stderr.write(out + "\n")
            sys.exit(1)
print("branch/call/overflow host check PASS")
