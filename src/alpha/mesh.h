#pragma once
// Counters.Counters 13d0800b/954cb477. Bake the cut-out before opaque BLAS
// construction. Data is owned per draw. No reuse by pointer or draw ordinal.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace ts4alpha {
inline constexpr uint32_t counterVS=0x13d0800b, counterPS=0x954cb477;
struct Mask {
 unsigned w{},h{};
 bool wrapU{},wrapV{};
 std::vector<uint8_t> a;
 bool decode(unsigned width,unsigned height,const void* source,size_t pitch) {
  a.clear(); w=h=0;
  if(!source || !width || !height || width>128 || height>128 ||
     width%4 || height%4 || pitch<size_t(width)*4 || pitch>1048576)return false;
  w=width; h=height;
  a.resize(w*h);
  for(unsigned y=0;y<h;y+=4)for(unsigned x=0;x<w;x+=4){
   const auto* p=static_cast<const uint8_t*>(source)+(y/4)*pitch+x*4;
   // BC3 alpha endpoints and sixteen little-endian 3-bit indices.
   unsigned lut[8]={p[0],p[1],0,0,0,0,0,255};
   unsigned n=lut[0]>lut[1]?7:5;
   for(unsigned k=1;k<n;k++)lut[k+1]=((n-k)*lut[0]+k*lut[1]+n/2)/n;
   uint64_t bits=0;
   for(int i=0;i<6;i++)bits|=uint64_t(p[2+i])<<(i*8);
   for(unsigned i=0;i<16;++i,bits>>=3)a[(y+i/4)*w+x+i%4]=uint8_t(lut[bits&7]);
  }
  return true;
 }
};

namespace detail {
// Axis-aligned run coalescing preserves large opaque slabs without cutting
// their interior into texel-sized triangles. Evaluate bilinear alpha >= .5
// at 4x4 subtexel centers, reducing the grid only on budget exhaustion.
// Height planes in contrast are clipped exactly.
struct Rect {int x0,x1,y0,y1;};
struct Grid {
 int scale;
 std::vector<Rect> rects;
 double minU=1.,maxU=0.,minV=1.,maxV=0.;
};
inline unsigned index(int i,unsigned size,bool wrap) {
 if(i<0)return wrap?size-1:0;
 if(unsigned(i)>=size)return wrap?0:size-1;
 return unsigned(i);
}
inline bool regions(const Mask& m,Grid& grid) {
 if(!m.w||!m.h||m.w>128||m.h>128||m.a.size()!=size_t(m.w)*m.h)return false;
 const int scale=grid.scale;
 auto& result=grid.rects;
 const int nx=int(m.w)*scale,ny=int(m.h)*scale;
 const auto range=std::minmax_element(m.a.begin(),m.a.end());
 if(*range.first>=128){result.push_back({0,nx,0,ny});return true;}
 if(*range.second<128)return true;
 int x0=nx,x1=0,y0=ny,y1=0;
 std::array<int,128*4> last;
 last.fill(-1);
 const int unit=scale*2;
 for(int y=0;y<ny;y++){
  const int py=y*2+1+scale;
  const auto* above=m.a.data()+index(py/unit-1,m.h,m.wrapV)*m.w;
  const auto* below=m.a.data()+index(py/unit,m.h,m.wrapV)*m.w;
  const int fy=py%unit;
  // Linear interpolation first along V, then U. Integer threshold
  // includes equality. Keep 1/255 units until the final comparison.
  std::array<int,130> v;
  for(unsigned i=0;i<m.w;i++)v[i+1]=above[i]*(unit-fy)+below[i]*fy;
  v[0]=v[m.wrapU?m.w:1]; v[m.w+1]=v[m.wrapU?1:m.w];
  int begin=-1;
  for(int x=0;x<=nx;x++){
   const int px=x*2+1+scale,ix=px/unit,fx=px%unit;
   const bool inside=x<nx && (v[ix]*(unit-fx)+v[ix+1]*fx)*2>=255*unit*unit;
   if(!inside&&x<nx){
    x0=(std::min)(x0,x);x1=(std::max)(x1,x+1);
    y0=(std::min)(y0,y);y1=y+1;
   }
   if(inside){
    if(begin<0)begin=x;
   } else if(begin>=0) {
    const int id=last[begin];
    if(id>=0&&result[id].y1==y&&result[id].x1==x)++result[id].y1;
    else {
     if(result.size()>=1024)return false;
     last[begin]=int(result.size());
     result.push_back({begin,x,y,y+1});
    }
    begin=-1;
   }
  }
 }
 grid.minU=double(x0)/nx;grid.maxU=double(x1)/nx;
 grid.minV=double(y0)/ny;grid.maxV=double(y1)/ny;
 return true;
}
using Vertex=std::array<double,6>; // xyz, TEXCOORD6.xyz
struct Poly {
 Vertex p[10]; // convex triangle clipped against six half-spaces
 unsigned n;
};
inline void clip(Poly& poly,unsigned axis,double plane,bool lower) {
 if(!poly.n)return;
 Poly temp;
 temp.n=0;
 Vertex a=poly.p[poly.n-1];
 for(unsigned i=0;i<poly.n;i++) {
  const Vertex b=poly.p[i];
  const double da=a[axis]-plane,db=b[axis]-plane;
  if((da<0&&db>0)||(da>0&&db<0)) {
   auto& c=temp.p[temp.n++];
   for(unsigned k=0;k<6;k++)c[k]=a[k]+(b[k]-a[k])*(da/(da-db));
   c[axis]=plane;
  }
  if(lower?db>=0:db<=0)temp.p[temp.n++]=b;
  a=b;
 }
 poly.n=temp.n;
 std::copy_n(temp.p,temp.n,poly.p);
}
inline bool emit(const Poly& poly,std::vector<float>& tmp,size_t budget){
 for(unsigned i=2;i<poly.n;++i){
  if(tmp.size()/9>=budget)return false;
  for(unsigned j:{0u,i-1,i})for(unsigned c=0;c<3;c++)tmp.push_back(float(poly.p[j][c]));
 }
 return true;
}
inline void range(const Poly& poly,unsigned axis,double& lo,double& hi){
 lo=hi=poly.p[0][axis];
 for(unsigned j=1;j<poly.n;j++) {
  lo=(std::min)(lo,poly.p[j][axis]);hi=(std::max)(hi,poly.p[j][axis]);
 }
}
inline bool cut(const Poly& triangle,const Mask& m,const Grid& grid,
                std::vector<float>& tmp,size_t budget,size_t& work) {
 const auto& rects=grid.rects;
 const int scale=grid.scale;
 double low,high;
 range(triangle,5,low,high);
 const int nx=int(m.w)*scale,ny=int(m.h)*scale;
 if(high<0||low>1||(rects.size()==1&&rects[0].x1-rects[0].x0==nx&&
                    rects[0].y1-rects[0].y0==ny))return emit(triangle,tmp,budget);
 // Large vertical sides would otherwise be subdivided along every boundary
 // row of a sink hole even if they are completely outside the cutout.
 if(!rects.empty()){
  double u0,u1,v0,v1;
  range(triangle,3,u0,u1);range(triangle,4,v0,v1);
  if((!m.wrapU||(u0>=0&&u1<1))&&((grid.minU>0&&u1<grid.minU)||(grid.maxU<1&&u0>=grid.maxU)))
   return emit(triangle,tmp,budget);
  if((!m.wrapV||(v0>=0&&v1<1))&&((grid.minV>0&&v1<grid.minV)||(grid.maxV<1&&v0>=grid.maxV)))
   return emit(triangle,tmp,budget);
 }
 Poly center=triangle;
 if(low<0){
  Poly outer=triangle;
  clip(outer,5,0,false);
  if(!emit(outer,tmp,budget))return false;
  clip(center,5,0,true);
 }
 if(high>1){
  Poly outer=triangle;
  clip(outer,5,1,true);
  if(!emit(outer,tmp,budget))return false;
  clip(center,5,1,false);
 }
 if(center.n<3||rects.empty())return true;
 double x0,x1,y0,y1;
 range(center,3,x0,x1); range(center,4,y0,y1);
 const int firstU=m.wrapU?int(std::floor(x0)):0,lastU=m.wrapU?int(std::floor(x1)):0;
 const int firstV=m.wrapV?int(std::floor(y0)):0,lastV=m.wrapV?int(std::floor(y1)):0;
 const size_t cost=rects.size()*size_t(lastU-firstU+1)*size_t(lastV-firstV+1);
 if(cost>work)return false;
 work-=cost;
 for(int j=firstV;j<=lastV;j++)for(int i=firstU;i<=lastU;i++)for(auto r:rects){
  const double u0=(!m.wrapU&&!r.x0)?-65537.:i+double(r.x0)/nx;
  const double u1=(!m.wrapU&&r.x1==nx)?65537.:i+double(r.x1)/nx;
  const double v0=(!m.wrapV&&!r.y0)?-65537.:j+double(r.y0)/ny;
  const double v1=(!m.wrapV&&r.y1==ny)?65537.:j+double(r.y1)/ny;
  // Half-open upper bounds avoid double emission on vertical faces
  // whose UV projection collapses to a point or line.
  if(x1<u0||x0>=u1||y1<v0||y0>=v1)continue;
  Poly piece=center;
  if(x0<u0)clip(piece,3,u0,true);
  if(x1>u1)clip(piece,3,u1,false);
  if(y0<v0)clip(piece,4,v0,true);
  if(y1>v1)clip(piece,4,v1,false);
  if(!emit(piece,tmp,budget))return false;
 }
 return true;
}
} // namespace detail

// Exact, bounded memoization of mask tessellation only. UVs, vertices, budget
// and the result of clipping are still evaluated afresh for every draw.
// The caller owns a cache on its immediate thread. No global D3D resources.
class RegionCache {
 struct Entry {Mask mask;detail::Grid grid;};
 std::array<Entry,8> entries{};
 size_t next=0;
public:
 void clear(){entries={};next=0;}
 const detail::Grid* find(const Mask& mask,int scale)const {
  for(const auto& item:entries){
   const auto& m=item.mask;
   if(item.grid.scale==scale&&m.w==mask.w&&m.h==mask.h&&m.wrapU==mask.wrapU&&m.wrapV==mask.wrapV&&
      m.a==mask.a)return &item.grid;
  }
  return nullptr;
 }
 const detail::Grid* resolve(const Mask& mask,int scale){
  if(scale!=4&&scale!=2&&scale!=1)return nullptr;
  if(auto* hit=find(mask,scale))return hit;
  detail::Grid grid{scale,{}};
  if(!detail::regions(mask,grid))return nullptr;
  Entry fresh{mask,std::move(grid)};
  auto& slot=entries[next];
  slot=std::move(fresh);
  next=(next+1)%entries.size();
  return &slot.grid;
 }
};

// xyz and out are packed xyz triples. stride is in floats, for uvz only.
// A rejected draw never contributes even a partial or solid approximation.
inline bool bake(const Mask& mask,const float* xyz,const float* uvz,size_t vertices,
                 size_t stride,std::vector<float>& out,size_t budget=2048,int* usedScale=nullptr,
                 RegionCache* cache=nullptr) {
 if(usedScale)*usedScale=0;
 if(!xyz||!uvz||!vertices||vertices%3||vertices>12288||stride<3||stride>64||
    out.size()%9||budget>8192||!budget)return false;
 std::vector<float> tmp;
 tmp.reserve((std::min)(vertices*3,budget*9));
 for(int scale:{4,2,1}){
  detail::Grid computed{scale,{}};
  const auto* grid=cache?cache->resolve(mask,scale):
                   detail::regions(mask,computed)?&computed:nullptr;
  if(!grid)return false;
  tmp.clear();
  size_t work=131072;
  bool complete=true;
  for(size_t t=0;t<vertices;t+=3){
   detail::Poly p{};
   p.n=3;
   for(unsigned j=0;j<3;j++)for(unsigned k=0;k<3;k++){
    p.p[j][k]=xyz[(t+j)*3+k];
    p.p[j][k+3]=uvz[(t+j)*stride+k];
    if(!(std::abs(p.p[j][k])<65536&&std::abs(p.p[j][k+3])<65536))return false;
   }
   if(!detail::cut(p,mask,*grid,tmp,budget,work)){complete=false;break;}
  }
  if(!complete)continue;
  out.insert(out.end(),tmp.begin(),tmp.end());
  if(usedScale)*usedScale=scale;
  return true;
 }
 return false;
}
} // namespace ts4alpha
