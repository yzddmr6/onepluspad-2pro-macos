// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "DpuScale.h"
#include <cassert>
#include <map>
#include <cstdio>
using namespace pianodpu::scale;
struct Hw {std::map<unsigned long long,unsigned>r;unsigned rd(unsigned long long p){return r[p];}void wr(unsigned long long p,unsigned v){r[p]=v;}};
int main(){
 for(auto dims:{std::pair<unsigned,unsigned>{4522,3200},{3876,2742},{3392,2400},{3016,2134},{2714,1920}}){
  unsigned step=0;
  for(unsigned p=0;p<4;++p){Axis a;assert(axis(dims.first,3392,p*848,848,a));if(p)assert(a.step==step);step=a.step;
   assert(a.first+a.count<=dims.first);for(unsigned x=0;x<848;++x){auto global=(static_cast<unsigned long long>(p*848+x)*step);auto local=(static_cast<unsigned long long>(a.first)<<21)+a.phase+static_cast<unsigned long long>(x)*step;assert(global==local);}}
  Axis y;assert(axis(dims.second,2400,0,2400,y));assert(y.first+y.count<=dims.second);
 }
 Hw h;const unsigned long long b=0x1000;h.r[b+0xa00]=0x3004;h.r[b]=(2400u<<16)|848;h.r[b+8]=1696;h.r[b+12]=h.r[b];
 for(auto r:kRegs) if(!h.r.count(b+r))h.r[b+r]=0;
 auto original=h.r;Saved s;assert(capture(h,b,s,3392,2400));assert(supported(s,4522,3200,3392,2400));
 program(h,b,s,4522,3200,3392,2400,0,0);assert(h.rd(b+0xa04)==0x80034001);assert(h.rd(b+0xc)==original[b+0xc]);restore(h,b,s);assert(h.r==original);
 Axis bad;assert(!axis(0,3392,0,848,bad));assert(!axis(4522,3392,3000,848,bad));h.r[b+0xa00]=0x1002;assert(!capture(h,b,s,3392,2400));
 puts("five scales: source bounds, shared split-pipe phases, register restoration and unsupported hardware guards passed");
}
