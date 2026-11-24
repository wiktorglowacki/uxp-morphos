#!/usr/bin/env python3
"""Execute actual PPC sqrt emitters with binary64/FMA and FPSCR/branch semantics."""
from pathlib import Path
import subprocess
import sys
import tempfile

backend = Path(__file__).resolve().parents[3] / 'jit/osxppc'
source = Path(sys.argv[1]) if len(sys.argv) > 1 else backend / 'CodeGenerator-ppc.cpp'
text = source.read_text()
def method(signature):
    start = text.index(signature)
    return text[start:text.index('\n}\n', start) + 3]
methods = '\n'.join(method(s) for s in [
    'static void\nFPRSqrt(', 'void\nCodeGeneratorPPC::visitSqrtD(',
    'void\nCodeGeneratorPPC::visitSqrtF(', 'void\nCodeGeneratorPPC::visitPowHalfD('])
# These are the helper's hard-coded scratch registers, not LIR temporaries.
architecture = (backend / 'Architecture-ppc.h').read_text()
float_mask = architecture[architecture.index('// The allocator is not allowed to use f0'):]
float_mask = float_mask[:float_mask.index(';')]
for reg in ('f0', 'f2', 'f3'):
    assert 'FloatRegisters::' + reg in float_mask

prefix = r'''
#include <cassert>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
#include <sys/resource.h>
#define MOZ_ASSERT assert
#define ADBlock(message) ((void)0)
struct Register { unsigned code; };
struct FloatRegister { unsigned code; };
const Register tempRegister{0}, stackPointerRegister{1};
const FloatRegister fpTempRegister{0}, ScratchDoubleReg{0}, f2{2}, f3{3};
const unsigned cr0=0, cr1=1, cr7=7;
struct BufferOffset { unsigned id; };
struct Assembler {
    enum Condition { Equal=0x2c, GreaterThan=0x1c, GreaterThanOrEqual=0x04,
                     SOBit=0x3c, DoubleNotEqualOrUnordered=0x124 };
    enum Hint { LikelyB };
};
static uint64_t bits(double value) { uint64_t b; memcpy(&b,&value,8); return b; }
static double number(uint64_t b) { double value; memcpy(&value,&b,8); return value; }
template<class T> T NegativeInfinity() { return -std::numeric_limits<T>::infinity(); }
struct MacroAssembler : Assembler {
    double fpr[32] = {};
    uint32_t gpr[32] = {};
    unsigned cr[8] = {};
    uint32_t fpscr = 0xff000200; // Pre-existing sticky flags must not select the result.
    std::map<uint32_t,uint32_t> memory;
    unsigned serial=0, skippedUntil=0, estimates=0, madds=0, nmsubs=0;
    bool approximate;
    explicit MacroAssembler(bool estimate) : approximate(estimate) {}
    bool active() const { return !skippedUntil; }
    void mtfsb0(unsigned bit) { if(active()) fpscr &= ~(1u<<(31-bit)); }
    void fmr(FloatRegister d,FloatRegister s) { if(active()) fpr[d.code]=fpr[s.code]; }
    void fsqrt(FloatRegister d,FloatRegister s) { if(active()) fpr[d.code]=std::sqrt(fpr[s.code]); }
    void loadConstantDouble(double value,FloatRegister d) {
        if(!active()) return;
        // Actual ma_lid: two reserved GPR scratches, stack restored, no CR write.
        gpr[0]=uint32_t(bits(value)>>32); gpr[12]=uint32_t(bits(value));
        fpr[d.code]=value;
    }
    void zeroDouble(FloatRegister d) { if(active()) fpr[d.code]=0; }
    void fcmpu(unsigned field,FloatRegister a,FloatRegister b) {
        if(!active())return;
        double x=fpr[a.code],y=fpr[b.code];
        cr[field]=std::isnan(x)||std::isnan(y)?1:x<y?8:x>y?4:2;
    }
    void fcmpu(FloatRegister a,FloatRegister b) { fcmpu(cr0,a,b); }
    void estimate(FloatRegister d,FloatRegister s,bool record) {
        if(!active())return;
        double x=fpr[s.code];
        std::feclearexcept(FE_ALL_EXCEPT);
        volatile double operand=x;
        double z=1.0/std::sqrt(operand);
        int status=std::fetestexcept(FE_INVALID|FE_DIVBYZERO|FE_INEXACT);
        if(status&FE_DIVBYZERO)fpscr|=(1u<<31)|(1u<<26);
        if(status&FE_INVALID)fpscr|=(1u<<31)|(1u<<29)|(1u<<9);
        // QEMU computes sqrt+division and propagates their inexact exception.
        if(!approximate && (status&FE_INEXACT))fpscr|=(1u<<31)|(1u<<25);
        // Also exercise a hardware-like low-precision estimate, with no XX.
        if(approximate && std::isfinite(z) && z>0)z=number(bits(z)&~((uint64_t(1)<<40)-1));
        unsigned classification=std::isnan(z)?0x11:z==0?2:std::isinf(z)?5:4;
        fpscr=(fpscr&~(0x1fu<<12))|(classification<<12);
        fpr[d.code]=z; ++estimates;
        if(record)cr[1]=fpscr>>28;
    }
    void frsqrte(FloatRegister d,FloatRegister s) { estimate(d,s,false); }
    void frsqrte_rc(FloatRegister d,FloatRegister s) { estimate(d,s,true); }
    void mcrfs(unsigned field,unsigned source) {
        if(!active())return;
        cr[field]=(fpscr>>(28-4*source))&15;
        // mcrfs clears exception-status bits, not FPRF classification bits.
        if(source==1)fpscr&=~0x0f000000u;
    }
    bool matches(Condition condition,unsigned field) const {
        if(condition==DoubleNotEqualOrUnordered)return cr[field]!=2;
        unsigned bit=unsigned(condition)>>4;
        bool set=(cr[field]&(8u>>bit))!=0;
        return (unsigned(condition)&8)?set:!set;
    }
    BufferOffset _bc(int offset,Condition condition,unsigned field=0,Hint=LikelyB) {
        assert(offset==0); BufferOffset b{++serial};
        if(active()&&matches(condition,field))skippedUntil=b.id;
        return b;
    }
    BufferOffset _b(int offset) {
        assert(offset==0); BufferOffset b{++serial}; if(active())skippedUntil=b.id;return b;
    }
    void bindSS(BufferOffset b) { if(skippedUntil==b.id)skippedUntil=0; }
    void x_lis(Register d,uint32_t v) { if(active())gpr[d.code]=v<<16; }
    void stwu(Register s,Register base,int offset) {
        if(active()) { uint32_t value=gpr[s.code];gpr[base.code]+=offset;memory[gpr[base.code]]=value; }
    }
    void lfs(FloatRegister d,Register base,int offset) {
        if(active()) { uint32_t b=memory.at(gpr[base.code]+offset);float x;memcpy(&x,&b,4);fpr[d.code]=x; }
    }
    void addi(Register d,Register s,int n) { if(active())gpr[d.code]=gpr[s.code]+n; }
    void fmul(FloatRegister d,FloatRegister a,FloatRegister b) { if(active())fpr[d.code]=fpr[a.code]*fpr[b.code]; }
    void fadd(FloatRegister d,FloatRegister a,FloatRegister b) { if(active())fpr[d.code]=fpr[a.code]+fpr[b.code]; }
    void fmadd(FloatRegister d,FloatRegister a,FloatRegister c,FloatRegister b) {
        if(active()) { fpr[d.code]=std::fma(fpr[a.code],fpr[c.code],fpr[b.code]);++madds; }
    }
    void fnmsub(FloatRegister d,FloatRegister a,FloatRegister c,FloatRegister b) {
        if(active()) { fpr[d.code]=std::fma(-fpr[a.code],fpr[c.code],fpr[b.code]);++nmsubs; }
    }
    void frsp(FloatRegister d,FloatRegister s) { if(active())fpr[d.code]=double(float(fpr[s.code])); }
    void fneg(FloatRegister d,FloatRegister s) { if(active())fpr[d.code]=-fpr[s.code]; }
};
struct LSqrtD { unsigned src,dst; unsigned input()const{return src;} unsigned output()const{return dst;} };
struct LSqrtF : LSqrtD {};
struct LPowHalfD : LSqrtD {};
static FloatRegister ToFloatRegister(unsigned code) { return {code}; }
struct CodeGeneratorPPC {
    MacroAssembler masm;
    explicit CodeGeneratorPPC(bool approximate) : masm(approximate) {}
    void visitSqrtD(LSqrtD*);void visitSqrtF(LSqrtF*);void visitPowHalfD(LPowHalfD*);
};
'''
main = r'''
static void check(double value,unsigned mode,bool alias,bool approximate) {
    if(mode==1)value=double(float(value));
    CodeGeneratorPPC code(approximate);auto& m=code.masm;
    for(unsigned i=0;i<32;i++){m.fpr[i]=100+i;m.gpr[i]=0x55550000+i;}
    unsigned input=4,output=alias?input:5;
    m.fpr[input]=value;m.gpr[1]=0x1000;
    if(mode==0){LSqrtD ins{input,output};code.visitSqrtD(&ins);}
    if(mode==1){LSqrtF ins;ins.src=input;ins.dst=output;code.visitSqrtF(&ins);}
    if(mode==2){LPowHalfD ins;ins.src=input;ins.dst=output;code.visitPowHalfD(&ins);}
    double expected=mode==2&&value==0?0:mode==2&&value==-INFINITY?INFINITY:std::sqrt(value);
    if(mode==1)expected=double(float(expected));
    double got=m.fpr[output];
    if(!(std::isnan(got)&&std::isnan(expected)) && bits(got)!=bits(expected)) {
        printf("SQRT mismatch mode=%u alias=%u approximate=%u x=%a got=%a expected=%a\n",mode,alias,approximate,value,got,expected);
        fflush(stdout);assert(false);
    }
    assert(!m.skippedUntil && m.gpr[1]==0x1000);
    for(unsigned i=0;i<32;i++) {
        if(i!=0&&i!=2&&i!=3&&i!=output)assert(bits(m.fpr[i])==bits(i==input?value:100+i));
        if(i!=0&&i!=1&&i!=12)assert(m.gpr[i]==0x55550000+i);
    }
#if defined(_PPC970_)
    assert(m.estimates==0 && m.madds==0 && m.nmsubs==0);
#else
    if(value>0&&std::isfinite(value)) {
        assert(m.madds==4 && m.nmsubs==4); // Actual three NR steps and final FMA correction.
        bool small=value<0x1p-968;
        assert(m.estimates==unsigned(small?2:1));
        assert(m.cr[7]==unsigned(value<0x1p-968?8:value>0x1p-968?4:2));
    } else assert(m.madds==0&&m.nmsubs==0);
#endif
}
static void all(double value) {
    for(unsigned mode=0;mode<3;mode++)for(bool alias:{false,true})for(bool estimate:{false,true})check(value,mode,alias,estimate);
}
int main() {
    struct rlimit limit={0,0};setrlimit(RLIMIT_CORE,&limit);
    assert(bits(0x1p-968)==UINT64_C(0x0370000000000000));
    assert(bits(0x1p1022)==UINT64_C(0x7fd0000000000000));
    assert(bits(0x1p-511)==UINT64_C(0x2000000000000000));
    // Inexact estimate triggers the old FX shortcut; MIN_VALUE triggers its range failures.
    all(2);all(number(UINT64_C(0x0010000000000003)));
    all(std::numeric_limits<double>::denorm_min());
    for(double value:{0.,-0.,-1.,-4.,1.,4.,0.25,1e-310,1e-200,1e200,
                       double(INFINITY),double(-INFINITY),double(NAN),
                       std::numeric_limits<double>::max(),std::numeric_limits<double>::min(),
                       double(std::numeric_limits<float>::denorm_min()),
                       double(std::numeric_limits<float>::min()),
                       double(std::numeric_limits<float>::max())})all(value);
    for(uint64_t i=0;i<48;i++) {
        all(number(UINT64_C(0x0010000000000000)+i)); // Includes DBL_MIN+3/7/11 ulp.
        all(number(UINT64_C(0x000fffffffffffff)-i));
        all(number(UINT64_C(0x7fefffffffffffff)-i));
    }
    const uint64_t threshold=bits(0x1p-968);
    for(int64_t d=-32;d<=32;d++)all(number(threshold+d));
    uint64_t random=UINT64_C(0xd65a01b71989);
    for(unsigned i=0;i<4096;i++) {
        random^=random<<13;random^=random>>7;random^=random<<17;
        uint64_t b=random&UINT64_C(0x7fffffffffffffff);
        if(b<UINT64_C(0x7ff0000000000000))all(number(b));
    }
    puts("PPC extracted sqrt emitters PASS: double/float32/powHalf, FPSCR, aliases, tiny/extreme values");
}
'''
with tempfile.TemporaryDirectory(prefix='ppc-sqrt-') as directory:
    cpp = Path(directory) / 'sqrt.cpp'
    exe = Path(directory) / 'sqrt'
    cpp.write_text(prefix + methods + main)
    for defines in ([], ['-D_PPC970_=1']):
        subprocess.run(['c++', '-std=gnu++11', '-O2', '-fno-builtin-sqrt',
                        '-ffp-contract=off', '-Wall', '-Wextra', '-Werror',
                        '-Wno-cpp', *defines, str(cpp), '-lm', '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
