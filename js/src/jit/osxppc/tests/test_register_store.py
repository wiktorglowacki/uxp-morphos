"""Exercise actual PPC emitter bodies with a 32-bit instruction recorder.

This checks offsets/ordering/SP accounting; native generated-code execution
remains a separate qualification gate.
"""
from pathlib import Path
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parent.parent / 'MacroAssembler-ppc.cpp'


def body(text, name):
    start = text.index('MacroAssembler::' + name + '(')
    opening = text.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return 'void\n' + text[start:end] + '\n'


def main():
    source = SOURCE.read_text()
    program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
#include <vector>
#define MOZ_ASSERT(x) assert(x)
#define MOZ_ASSERT_IF(c,x) assert(!(c) || (x))
#define intptr_t int32_t
using Register = int;
constexpr int StackPointer=1, stackPointerRegister=1, tempRegister=0, lr=11;
struct Address { int base, offset; Address(int b,int o):base(b),offset(o){} };
struct RegSet { std::vector<int> regs; size_t size()const{return regs.size();} };
struct LiveRegisterSet {
  RegSet g,f;
  RegSet gprs()const{return g;} RegSet fpus()const{return f;}
  bool has(int r)const{return std::find(g.regs.begin(),g.regs.end(),r)!=g.regs.end();}
};
struct GeneralRegisterBackwardIterator {
  RegSet set; int i;
  explicit GeneralRegisterBackwardIterator(RegSet s):set(s),i(int(s.size())-1){}
  bool more()const{return i>=0;} int operator*()const{return set.regs[i];}
  void operator++(){--i;}
};
using FloatRegisterBackwardIterator=GeneralRegisterBackwardIterator;
struct MacroAssembler {
  int regs[32], sp=4096, framePushed=12, link=54321;
  std::map<int,std::pair<int,int>> memory;
  MacroAssembler(){for(int i=0;i<32;++i)regs[i]=1000+i;}
  int base(int r)const{return r==StackPointer?sp:regs[r];}
  void reserveStack(int n){sp-=n;framePushed+=n;}
  void x_mflr(int scratch){regs[scratch]=link;}
  void storePtr(int r,Address a){memory[base(a.base)+a.offset]={regs[r],4};}
  void stw(int r,int b,int o){storePtr(r,Address(b,o));}
  void storeDouble(int r,Address a){memory[base(a.base)+a.offset]={2000+r,8};}
  void PushRegsInMask(LiveRegisterSet);
  void storeRegsInMask(LiveRegisterSet,Address,Register);
};
'''
    program += body(source, 'PushRegsInMask')
    program += body(source, 'storeRegsInMask')
    program += r'''
int main() {
  std::mt19937 random(54);
  unsigned cases=0;
  for(unsigned mask=0;mask<1024;++mask) {
    LiveRegisterSet set;
    int scratch=3;
    for(int r=4;r<32;++r) {
      if(r==12||r==16||r==17||r==18)continue;
      if((random()&3)==0)set.g.regs.push_back(r);
    }
    for(int r=1;r<32;++r)if((random()&3)==0)set.f.regs.push_back(r);
    if(mask==0)set={};
    if(mask==1)set={{{lr}}, {}};
    if(mask==2)set={{}, {{1,2,3}}};
    for(int padding:{0,4,16,128}) {
      for(int destBase:{StackPointer,12}) {
        MacroAssembler pushed,stored;
        int bytes=set.g.size()*4+set.f.size()*8;
        pushed.sp=stored.sp+padding+bytes;
        stored.regs[12]=stored.sp;
        pushed.regs[12]=stored.regs[12];
        pushed.PushRegsInMask(set);
        stored.storeRegsInMask(set,Address(destBase,padding+bytes),scratch);
        assert(stored.sp==4096&&stored.framePushed==12&&stored.link==54321);
        assert(stored.memory==pushed.memory);
        assert(stored.memory.size()==set.g.size()+set.f.size());
        int previousEnd=4096+padding;
        for(auto item:stored.memory) {
          assert(item.first==previousEnd);
          previousEnd+=item.second.second;
        }
        assert(previousEnd==4096+padding+bytes);
        ++cases;
      }
    }
  }
  std::printf("PPC register-store layout: %u cases PASS\n",cases);
}
'''
    with tempfile.TemporaryDirectory(prefix='foxglove-ppc-store-') as directory:
        cpp = Path(directory) / 'check.cpp'
        binary = Path(directory) / 'check'
        cpp.write_text(program)
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-D_GLIBCXX_DEBUG', str(cpp), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
