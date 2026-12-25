#pragma once
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ts4alpha {
// 4x4 triangular opacity grid. Each set bit accepts one microtriangle.
// Keep the original winding, including for the downward-pointing cells.
inline bool foliage(const float* xyz,std::uint32_t mask,std::vector<float>& out,std::size_t budget) {
 if(!xyz||mask>0xffffu||out.size()%9)return false;
 if(!mask)return true;
 for(unsigned i=0;i<9;i++)if(!(std::abs(xyz[i])<65536.f))return false;
 struct Triangle {unsigned char ij[6];};
 // All larger triangles followed by singles in GS output order.
 static constexpr Triangle tri[]={
  {{0,0,4,0,0,4}}, // ffff
  {{0,0,3,0,0,3}}, // 139f
  {{0,1,3,1,0,4}}, // 4e7c
  {{1,0,4,0,1,3}}, // ff80
  {{0,0,2,0,0,2}}, // 0087
  {{2,0,2,2,0,2}}, // 0708
  {{0,1,2,1,0,3}}, // 021c
  {{0,2,2,2,0,4}}, // 0870
  {{1,0,3,0,1,2}}, // 1380
  {{1,1,3,1,1,3}}, // 4e00
  {{2,0,4,0,2,2}}, // f000
  {{0,0,1,0,0,1}}, // 0001
  {{1,0,1,1,0,1}}, // 0002
  {{0,1,1,1,0,2}}, // 0004
  {{1,1,1,2,0,2}}, // 0008
  {{0,2,1,2,0,3}}, // 0010
  {{1,2,1,3,0,3}}, // 0020
  {{0,3,1,3,0,4}}, // 0040
  {{1,0,2,0,1,1}}, // 0080
  {{2,0,2,1,1,1}}, // 0100
  {{1,1,2,1,1,2}}, // 0200
  {{2,1,2,2,1,2}}, // 0400
  {{1,2,2,2,1,3}}, // 0800
  {{2,0,3,0,2,1}}, // 1000
  {{3,0,3,1,2,1}}, // 2000
  {{2,1,3,1,2,2}}, // 4000
  {{3,0,4,0,3,1}}, // 8000
 };
 struct Cover {unsigned bits,n,ids[3];};
 // Every nonoverlapping combination of side 2, 3 or 4 triangles,
 // sorted by number of faces saved. Four side-2s equal the full face.
 static constexpr Cover covers[]={
  {0xffff,1,{0}},
  {0x0fff,3,{4,5,7}},
  {0xf78f,3,{4,5,10}},
  {0xf8f7,3,{4,7,10}},
  {0xff78,3,{5,7,10}},
  {0x139f,1,{1}},
  {0x4e7c,1,{2}},
  {0xff80,1,{3}},
  {0x078f,2,{4,5}},
  {0x08f7,2,{4,7}},
  {0x4e87,2,{4,9}},
  {0xf087,2,{4,10}},
  {0x0f78,2,{5,7}},
  {0xf708,2,{5,10}},
  {0xf21c,2,{6,10}},
  {0x1bf0,2,{7,8}},
  {0xf870,2,{7,10}},
  {0x0087,1,{4}},
  {0x0708,1,{5}},
  {0x021c,1,{6}},
  {0x0870,1,{7}},
  {0x1380,1,{8}},
  {0x4e00,1,{9}},
  {0xf000,1,{10}},
  {0,0,{}}
 };
 const auto* best=covers;
 while((mask&best->bits)!=best->bits)++best;
 mask^=best->bits;
 const std::size_t needed=best->n+unsigned(std::popcount(mask));
 if(needed>budget)return false;
 const auto base=out.size();
 // Barycentric evaluation in double yields identical vertices regardless of
 // which adjacent face was processed first or how it was merged.
 double v[9];
 for(unsigned i=0;i<9;i++)v[i]=xyz[i];
 out.resize(base+needed*9);
 float* write=out.data()+base;
 auto emit=[&](unsigned id){
  const auto* ij=tri[id].ij;
  for(unsigned j=0;j<6;j+=2){
   double b=ij[j],c=ij[j+1];
   for(unsigned k=0;k<3;k++)*write++=float(((4.-b-c)*v[k]+b*v[k+3]+c*v[k+6])*.25);
  }
 };
 for(unsigned j=0;j<best->n;j++)emit(best->ids[j]);
 for(;mask;mask&=mask-1)emit(11+unsigned(std::countr_zero(mask)));
 return true;
}
} // namespace ts4alpha
