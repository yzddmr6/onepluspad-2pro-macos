// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "DpuCursor.h"
#include <map>
#include <cassert>
#include <cstdio>
using namespace pianodpu;
struct Hw {std::map<uint64_t,uint32_t>r;uint32_t rd(uint64_t p){return r[p];}void wr(uint64_t p,uint32_t v){r[p]=v;}};
int main(){
 Hw h;const uint64_t c=kMdp+kCtlBase;h.r[c+kCtlPipeActive]=h.r[c+kCtlFetchActive]=0xf0000;
 for(unsigned n=0;n<4;++n){auto b=kMdp+kLmBase+kLmStride*n;h.r[b+kLmOutSize]=(kPanelHeight<<16)|(kPanelWidth/4);h.r[b+kLmOpMode]=(n&1)?1u<<31:0;h.r[b+lmStage(10)+4]=0xc0c0;}
 const uint64_t vig=kMdp+kPipes[0].base;h.r[vig+kSrcFormat]=0x236ff;h.r[vig+kUnpack]=0x03020001;
 cursor::State s;assert(s.capture(h,0,vig));auto old=h.r;
 cursor::Target t{0x18000000,512,0,0,128,64,1670,2300};s.program(h,t);
 auto left=kMdp+kPipes[8].base,right=kMdp+kPipes[9].base;
 assert(h.r[left+kSrcSize]==((64u<<16)|26));assert(h.r[right+kSrcSize]==((64u<<16)|102));
 assert(h.r[left+kOutXy]==((2300u<<16)|1670));assert(h.r[right+kOutXy]==(2300u<<16));assert(h.r[right+kSrcXy]==26);
 assert(h.r[c+kCtlPipeActive]==0xf0030);assert(h.r[kMdp+kLmBase+lmStage(10)+4]==0xc004);
 assert(h.r[kMdp+kLmBase+kLmStride*3+lmStage(10)+4]==0xc005);
 t.x=-100;t.y=-20;s.program(h,t);assert(h.r[left+kSrcSize]==((44u<<16)|28));assert(h.r[left+kSrcXy]==((20u<<16)|100));assert(h.r[c+kCtlPipeActive]==0xf0010);
 s.restore(h);assert(h.r==old);
 h.r[c+kCtlFetchActive]|=0x10;cursor::State busy;assert(!busy.capture(h,0,vig));
 puts("hardware cursor: split-half geometry, clipping, premultiplied blend selection, exact restore and occupied-pipe guard passed");
}
