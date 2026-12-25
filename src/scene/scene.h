#pragma once
// Triangle filtering and indexing for the ray scene. CPU only, keeps no
// pointers into the captures.
#include "../gather/scene.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>
#include <emmintrin.h>

namespace ts4scene {
namespace detail {
using Soup=std::vector<float>;
using Point=std::array<float,3>;
using Triangle=std::array<Point,3>;
inline constexpr float inf=std::numeric_limits<float>::infinity();
inline constexpr size_t maxInput=512*1024;
inline constexpr size_t maxOutput=128*1024;
inline float lo(float a,float b){return (std::min)(a,b);}
inline float hi(float a,float b){return (std::max)(a,b);}
inline bool sane(float v){return std::isfinite(v)&&std::abs(v)<131072.f;}
inline bool finite(const float* p){
 for(int i=0;i<9;++i)if(!sane(p[i]))return false;
 return true;
}
inline float min3(const float* p){return lo(p[0],lo(p[3],p[6]));}
inline float max3(const float* p){return hi(p[0],hi(p[3],p[6]));}
inline float centerY(const float* p){return p[1]+((p[4]-p[1])+(p[7]-p[1]))/3.f;}
inline float xzArea(const float* p) {
 return .5f*std::abs((p[3]-p[0])*(p[8]-p[2])-(p[5]-p[2])*(p[6]-p[0]));
}
inline bool degenerate(const float* p) {
 const double x=double(p[3])-p[0], y=double(p[4])-p[1], z=double(p[5])-p[2];
 const double u=double(p[6])-p[0], v=double(p[7])-p[1], w=double(p[8])-p[2];
 const double a=y*w-z*v,b=z*u-x*w,c=x*v-y*u;
 return a*a+b*b+c*c<1.e-14;
}
struct Bounds {
 float x0=inf,z0=inf,x1=-inf,z1=-inf;
 bool valid()const{return x1>x0&&z1>z0;}
 void add(float x,float z){x0=lo(x,x0);x1=hi(x,x1);z0=lo(z,z0);z1=hi(z,z1);}
 bool intersects(const float* p)const{
  return max3(p)>=x0&&min3(p)<=x1&&max3(p+2)>=z0&&min3(p+2)<=z1;
 }
 Bounds expand(float margin)const{return {x0-margin,z0-margin,x1+margin,z1+margin};}
 Bounds clip(Bounds b)const{return {hi(x0,b.x0),hi(z0,b.z0),lo(x1,b.x1),lo(z1,b.z1)};}
 float distance2(float x,float z)const{
  float dx=hi(0,hi(x0-x,x-x1)),dz=hi(0,hi(z0-z,z-z1));
  return dx*dx+dz*dz;
 }
};
inline Bounds bounds(const float* p){return {min3(p),min3(p+2),max3(p),max3(p+2)};}
// The room around the camera in steps, so that small moves change nothing.
struct Key {
 static constexpr float radius=16; // local half width, snapped focus
 std::array<int,6> camera{};
 bool operator==(const Key&)const=default;
 bool set(const gather::Snapshot& snap) {
  for(unsigned i=0;i<3;i++){
   const float eye=snap.camera[i],dir=snap.camera[32+i];
   if(!sane(eye)||!std::isfinite(dir)||std::abs(dir)>2)return false;
   camera[i]=int(std::round(eye*2));camera[3+i]=int(std::round(dir*32));
  }
  return true;
 }
 Bounds focus(float y)const {
  float x=.5f*camera[0],z=.5f*camera[2];
  const float dy=camera[4]/32.f;
  const float t=dy<-.05f?std::clamp((y-.5f*camera[1])/dy,0.f,radius*1.5f):radius*.375f;
  x+=t*(camera[3]/32.f);z+=t*(camera[5]/32.f);
  const float snap=lo(4.f,.5f*radius);
  x=std::round(x/snap)*snap;z=std::round(z/snap)*snap;
  return {x-radius,z-radius,x+radius,z+radius};
 }
};
struct Plane {
 Bounds b{};
 float y{},ceiling=inf,area{};
 uint32_t ranks{};
};
struct PlanePiece {
 float y,area;
 Bounds b;
};
inline bool receiver(const Soup& in,const Key& key,Plane& plane) {
 // Sort by height once, then combine only nearby triangles in the local
 // camera tile. A distant lot can have much more area than the active room.
 std::vector<PlanePiece> faces;
 faces.reserve(in.size()/9);
 const float tolerance=.002f;
 for(size_t j=0;j<in.size();j+=9){
  const float* p=in.data()+j;
  if(!finite(p)||max3(p+1)-min3(p+1)>2*tolerance)continue;
  const float a=xzArea(p),y=centerY(p);
  if(a<1.e-6f||!key.focus(y).intersects(p))continue;
  faces.push_back({y,a,bounds(p)});
 }
 if(faces.empty())return false;
 std::sort(faces.begin(),faces.end(),[](auto& a,auto& b){return a.y<b.y;});
 float best=-1;
 const float eyeY=.5f*key.camera[1];
 for(size_t i=0;i<faces.size();){
  const auto tile=key.focus(faces[i].y);
  const float cx=.5f*(tile.x0+tile.x1),cz=.5f*(tile.z0+tile.z1);
  Bounds b;
  double area=0,sum=0;
  float nearest=inf;
  unsigned n=0;
  const float top=faces[i].y+tolerance;
  do{
   const auto& f=faces[i++];
   const auto local=f.b.clip(tile);
   if(!local.valid())continue;
   // Weight large terrain patches only by their portion in this tile.
   float factor=(local.x1-local.x0)*(local.z1-local.z0)/
                ((f.b.x1-f.b.x0)*(f.b.z1-f.b.z0));
   float weight=f.area*factor;
   area+=weight;sum+=weight*double(f.y);++n;
   nearest=lo(nearest,local.distance2(cx,cz));
   b.add(local.x0,local.z0);b.add(local.x1,local.z1);
  }while(i<faces.size()&&faces[i].y<=top);
  if(area<=1.e-5||!b.valid())continue;
  float y=float(sum/area);
  // Faces above the camera can be ceilings.
  if(eyeY<y-.10f)continue;
  float w=float(area)/(1+.25f*nearest+.08f*(eyeY-y)*(eyeY-y));
  if(w>best){
   plane={b.expand(.125f),y,inf,float(area),n};best=w;
  }
 }
 if(!plane.b.valid())return false;
 for(const auto& f:faces) {
  if(f.y-plane.y<1.6f||!f.b.clip(plane.b).valid())continue;
  plane.ceiling=lo(plane.ceiling,f.y);
 }
 return true;
}
inline bool same(const Soup& a,const Soup& b) {
 if(a.size()!=b.size())return false;
 for(size_t i=0;i<a.size();i++)if(std::abs(a[i]-b[i])>.0002f)return false;
 return true;
}
inline bool coordinates(const float* a,const float* b,size_t n) {
 for(size_t i=0;i<n;i+=3)if(std::abs(a[i]-b[i])>.0002f||std::abs(a[i+2]-b[i+2])>.0002f)
  return false;
 return true;
}
// The select expression of the four observed Walls vertex shaders changes
// for TEXCOORD4.w >= 8. In d4b all sampled window and door plugs fell into
// this branch. Only admit the measured two ordinary states, not all w < 8.
// A hidden triangle can be a plug even though its B endpoint looks solid.
inline bool ordinaryWall(const gather::Snapshot& g,size_t vertex) {
 if(g.wallChoice.size()!=g.walls.size()/3||g.wallMix.size()!=g.wallChoice.size())return false;
 for(size_t j=vertex;j<vertex+3;++j) {
  const auto& c=g.wallChoice[j];
  if(!(c.cx==0.f&&c.cy==1.f&&c.cz==0.f&&(c.w==0.f||c.w==1.f)&&
       c.x==c.w&&g.wallMix[j]==c.x))return false;
 }
 return true;
}
// Full height of walls the game has cut away. Require a verified endpoint
// tuple and the same XZ for every vertex, then take one complete tuple
// whose three heights dominate the current triangle. Never synthesize a
// triangle from mutually exclusive A and B corners.
inline bool wallEndpoint(const float* raised,const float* current,float floor) {
 if(!finite(raised)||!finite(current)||!coordinates(raised,current,9)||
    min3(raised+1)<floor-.20f||max3(raised+1)>floor+5.f||degenerate(raised))return false;
 bool higher=false;
 for(size_t v=1;v<9;v+=3){
  float d=raised[v]-current[v];
  if(std::abs(d)<.0002f)continue;
  if(d<0||(std::abs(current[v]-(floor-101.f))>.12f&&
      !(std::abs(current[v]-(floor+.19140625f))<.015f&&raised[v]>floor+1.6f)))return false;
  higher=true;
 }
 return higher;
}
inline const Soup& endpoints(const gather::Snapshot& g,const Soup& observed,float floor,unsigned& restored,Soup& copy) {
 const auto n=observed.size();
 if(g.wallA.size()!=n||g.wallB.size()!=n||g.wallKnown.size()!=n/9||g.wallMix.size()!=n/3)return observed;
 copy=observed;
 for(size_t j=0;j<n;j+=9){
  if(g.wallKnown[j/9]!=1)continue;
  const auto* a=g.wallA.data()+j;
  const auto* b=g.wallB.data()+j;
  const auto* raw=g.walls.data()+j;
  if(!finite(a)||!finite(b)||!finite(raw)||!coordinates(a,raw,9)||!coordinates(b,raw,9))continue;
  const bool buried=min3(raw+1)<floor-.20f;
  // No speculative reconstruction on mixed buried/raised corners. Older
  // captures lack state fields and can recover an above-floor stub only.
  if((buried||!g.wallChoice.empty())&&!ordinaryWall(g,j/3))continue;
  if(buried&&(min3(raw+1)<floor-101.12f||max3(raw+1)>floor-100.88f))continue;
  bool match=true;
  for(size_t v=0;v<3;++v) {
   const float f=g.wallMix[j/3+v];
   const float y=a[3*v+1]+f*(b[3*v+1]-a[3*v+1]);
   if(!(f>=0&&f<=1&&std::abs(y-raw[3*v+1])<.00025f))match=false;
  }
  if(!match)continue;
  auto* dst=copy.data()+j;
  const bool useA=wallEndpoint(a,dst,floor),useB=wallEndpoint(b,dst,floor);
  if(useA==useB||(buried&&!useB))continue;
  std::copy_n(useA?a:b,9,dst);++restored;
 }
 return copy;
}

// Keep metadata on the triangle itself so clipping, partial sorting and
// duplicate removal never have to infer a source index from output order.
// The 24 payload bits fit in the original per-caster padding.
struct Caster {
 Triangle shape;
 uint32_t tag;
 uint8_t kind()const{return uint8_t(tag&255u);}
};
static_assert(sizeof(Caster)==40);
inline Triangle canonical(const float* p){
 Triangle tri{};
 for(size_t v=0;v<3;++v)for(size_t axis=0;axis<3;++axis) {
  const float value=p[v*3+axis];
  tri[v][axis]=value==0.f?0.f:value;
 }
 // Two-sided opaque geometry. Preserve all position bits except signed zero.
 if(tri[1]<tri[0])std::swap(tri[0],tri[1]);
 if(tri[2]<tri[1])std::swap(tri[1],tri[2]);
 if(tri[1]<tri[0])std::swap(tri[0],tri[1]);
 return tri;
}
inline bool before(const Caster& a,const Caster& b){
 static_assert(sizeof(Triangle)==sizeof(float)*9);
 const int cmp=std::memcmp(&a.shape,&b.shape,sizeof(Triangle));
 if(cmp)return cmp<0;
 if(a.kind()!=b.kind())return a.kind()<b.kind();
 return a.tag>b.tag; // stable order for equal geometry at a clipping boundary
}
// Exact equality of nine floats without a library call per triangle.
inline bool equalBits(const void* a,const void* b){
 const auto* p=static_cast<const char*>(a);
 const auto* q=static_cast<const char*>(b);
 const auto x=_mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(q)));
 const auto y=_mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+16)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(q+16)));
 uint32_t u,v;std::memcpy(&u,p+32,4);std::memcpy(&v,q+32,4);
 const auto z=_mm_or_si128(_mm_or_si128(x,y),_mm_cvtsi32_si128(int(u^v)));
 return _mm_movemask_epi8(_mm_cmpeq_epi8(z,_mm_setzero_si128()))==0xffff;
}
// finite(), a box test, degenerate() and canonical() of one source triangle
// in a single pass. Gives exactly the answers of the scalar functions.
struct TriangleFilter {
 __m128 lo,hi,limit,sign;
 // Closed box: reject only what lies completely outside of it.
 TriangleFilter(const Bounds& b,float y0,float y1):lo(_mm_setr_ps(b.x0,y0,b.z0,-inf)),hi(_mm_setr_ps(b.x1,y1,b.z1,inf)),
  limit(_mm_setr_ps(131072.f,131072.f,131072.f,inf)),sign(_mm_set1_ps(-0.f)){}
 static __m128 less(__m128 a,__m128 b){
  // Lexicographic a<b as a full mask. Index: lt.xyz | eq.xyz<<3.
  static constexpr auto table=[]{
   std::array<int32_t,64> t{};
   for(int i=0;i<64;++i){
    const int lt=i&7,eq=i>>3;
    t[size_t(i)]=(lt&1)||((eq&1)&&((lt&2)||((eq&2)&&(lt&4))))?-1:0;
   }
   return t;
  }();
  const int lt=_mm_movemask_ps(_mm_cmplt_ps(a,b))&7,eq=_mm_movemask_ps(_mm_cmpeq_ps(a,b))&7;
  return _mm_castsi128_ps(_mm_set1_epi32(table[size_t(lt|eq<<3)]));
 }
 static void order(__m128& a,__m128& b){ // smaller vertex first
  const auto swap=_mm_and_ps(less(b,a),_mm_xor_ps(a,b));
  a=_mm_xor_ps(a,swap);b=_mm_xor_ps(b,swap);
 }
 static float square(__m128 q){
  const auto s=_mm_mul_ps(q,q);
  return _mm_cvtss_f32(_mm_add_ss(_mm_add_ss(s,_mm_shuffle_ps(s,s,1)),_mm_shuffle_ps(s,s,2)));
 }
 static __m128 rotate(__m128 q){return _mm_shuffle_ps(q,q,_MM_SHUFFLE(3,0,2,1));}
 // The same test for a triangle which keeps the order of its vertices.
 bool accepts(const float* p)const{__m128 a,b,c;return load(p,a,b,c);}
 bool load(const float* p,__m128& a,__m128& b,__m128& c)const{
  const auto xyz=_mm_castsi128_ps(_mm_setr_epi32(-1,-1,-1,0));
  a=_mm_and_ps(_mm_loadu_ps(p),xyz);b=_mm_and_ps(_mm_loadu_ps(p+3),xyz);
  c=_mm_loadu_ps(p+5);
  c=_mm_and_ps(_mm_shuffle_ps(c,c,_MM_SHUFFLE(0,3,2,1)),xyz);
  const auto sane=_mm_and_ps(_mm_and_ps(_mm_cmplt_ps(_mm_andnot_ps(sign,a),limit),_mm_cmplt_ps(_mm_andnot_ps(sign,b),limit)),
                             _mm_cmplt_ps(_mm_andnot_ps(sign,c),limit));
  const auto low=_mm_min_ps(a,_mm_min_ps(b,c)),high=_mm_max_ps(a,_mm_max_ps(b,c));
  const auto inside=_mm_and_ps(_mm_cmpge_ps(high,lo),_mm_cmple_ps(low,hi));
  if(_mm_movemask_ps(_mm_and_ps(sane,inside))!=15)return false;
  // The float area decides clear cases, everything else the exact test.
  const auto u=_mm_sub_ps(b,a),v=_mm_sub_ps(c,a);
  const float area=square(_mm_sub_ps(_mm_mul_ps(u,rotate(v)),_mm_mul_ps(rotate(u),v)));
  return (area>1.e-8f&&area>1.e-8f*square(u)*square(v))||!degenerate(p);
 }
 bool operator()(const float* p,Triangle& out)const{
  __m128 a,b,c;
  if(!load(p,a,b,c))return false;
  // Adding +0 folds a negative zero and changes nothing else.
  const auto zero=_mm_setzero_ps();
  a=_mm_add_ps(a,zero);b=_mm_add_ps(b,zero);c=_mm_add_ps(c,zero);
  order(a,b);order(b,c);order(a,b);
  auto* t=out[0].data();
  _mm_storeu_ps(t,a);_mm_storeu_ps(t+3,b);
  _mm_store_sd(reinterpret_cast<double*>(t+6),_mm_castps_pd(c));
  _mm_store_ss(t+8,_mm_shuffle_ps(c,c,2));
  return true;
 }
};
// An open-addressed index removes repeated draws without sorting a full
// dynamic frame. Hash collisions always compare all nine actual coordinates.
// A slot holds the 1-based row and 12 hash bits, which reject nearly every
// foreign row without touching its coordinates. Callers with many rows hash
// a few of them ahead and prefetch the slots.
class GeometryIndex {
 std::vector<uint32_t> slots_;
 static constexpr uint32_t rowMask=(1u<<20)-1u;
 static_assert(maxInput<rowMask);
 size_t find(const std::vector<Caster>& items,const Triangle& t,uint64_t h)const {
  const size_t mask=slots_.size()-1;
  size_t cell=size_t(h)&mask;
  const uint32_t mark=uint32_t(h>>52);
  for(uint32_t slot;(slot=slots_[cell])!=0;cell=(cell+1)&mask)
   if(slot>>20==mark&&equalBits(&items[(slot&rowMask)-1].shape,&t))break;
  return cell;
 }
public:
 static uint64_t hash(const void* triangle) {
  uint64_t a[4];uint32_t b;
  std::memcpy(a,triangle,32);std::memcpy(&b,static_cast<const char*>(triangle)+32,4);
  uint64_t h=(a[0]+0x9e3779b97f4a7c15ull)*0xbf58476d1ce4e5b9ull;
  h^=std::rotl((a[1]+0xd6e8feb86659fd93ull)*0x94d049bb133111ebull,17);
  h^=std::rotl((a[2]+0xa0761d6478bd642full)*0xe7037ed1a0b428dbull,31);
  h^=std::rotl((a[3]+0x8ebc6af09c88c6e3ull)*0x589965cc75374cc3ull,47);
  h=(h^(h>>32)^b)*0x9fb21c651e98df25ull;
  h^=h>>29;h*=0xff51afd7ed558ccdull;
  return h^(h>>32);
 }
 void prefetch(uint64_t h)const {
  _mm_prefetch(reinterpret_cast<const char*>(slots_.data()+(size_t(h)&(slots_.size()-1))),_MM_HINT_T0);
 }
 void init(size_t count){
  slots_.assign(std::bit_ceil((std::max)(size_t(8),2*count)),0);
 }
 bool contains(const std::vector<Caster>& items,const Triangle& t)const {
  return slot(items,t)!=0;
 }
 uint32_t slot(const std::vector<Caster>& items,const Triangle& t)const {
  return slots_.empty()?0:slots_[find(items,t,hash(&t))]&rowMask;
 }
 bool insert(const std::vector<Caster>& items,const Caster& c){return insert(items,c,hash(&c.shape));}
 bool insert(const std::vector<Caster>& items,const Caster& c,uint64_t h) {
  auto& slot=slots_[find(items,c.shape,h)];
  if(slot)return false;
  slot=(uint32_t(&c-items.data())+1u)|uint32_t(h>>52)<<20;
  return true;
 }
 bool covers(const std::vector<Caster>& items,const Soup& old,const std::vector<uint32_t>* tags=nullptr,
             const std::vector<uint32_t>* mapped=nullptr)const {
  size_t next=0;
  for(size_t j=0;j<old.size();j+=9){
   Triangle t{};
   std::memcpy(&t,old.data()+j,sizeof(t));
   // Long runs keep their order. Try the row after the previous match.
   uint32_t at=next<items.size()&&equalBits(&items[next].shape,&t)?uint32_t(next+1):slot(items,t);
   if(!at)return false;
   next=at;
   if(!tags)continue;
   const auto before=(*tags)[j/9];
   const auto kind=items[at-1].kind();
   if((before&255u)!=kind)return false;
   // A reordered scene can be geometrically identical yet have different
   // light samples. Compare the packed tag of each corresponding surface.
   if(mapped&&kind!=9&&before!=(*mapped)[at-1])return false;
   if(mapped&&kind==9) {
    // Donor indices may change in a reordered draft. Reuse the old ordering
    // only if each restored segment points to the exact same donor shape.
    const uint32_t prev=before>>8,now=(*mapped)[at-1]>>8;
    if(!prev&&!now)continue;
    if(!prev||!now||prev>tags->size()||now>items.size())return false;
    Triangle donor{};
    std::memcpy(&donor,old.data()+9*(prev-1),sizeof(donor));
    if(donor!=items[now-1].shape)return false;
   }
  }
  return true;
 }
};
inline const gather::Snapshot* moving(const gather::Snapshot& g,const gather::Snapshot* poses){
 if(!poses)poses=&g;
 return poses->valid&&poses->epoch==g.epoch&&!poses->dynamics.empty()?poses:nullptr;
}
} // namespace detail
} // namespace ts4scene
