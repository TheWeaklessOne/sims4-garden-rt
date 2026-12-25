#pragma once
#include "scene.h"

namespace ts4scene::detail {
// Screen rays must keep the original short walls for normal/depth and AO.
// Append only the exposed portion above the actual top edge as tag 9. Bits
// 8..31 hold a 1-based visible wall face ID for a depth-validated color.
class WallFill {
 struct Donor {
  Point center{},normal{};
  uint32_t face{};
 };
 Soup selected_;
 std::vector<Donor> donors_;
 static Point center(const float* p) {
  return {(p[0]+p[3]+p[6])/3.f,(p[1]+p[4]+p[7])/3.f,(p[2]+p[5]+p[8])/3.f};
 }
 static bool upright(const float* p,Point& normal) {
  const float dx=p[3]-p[0],dy=p[4]-p[1],dz=p[5]-p[2];
  const float tx=p[6]-p[0],ty=p[7]-p[1],tz=p[8]-p[2];
  const float x=dy*tz-dz*ty,y=dz*tx-dx*tz,z=dx*ty-dy*tx;
  const float len=std::sqrt(x*x+z*z);
  if(!(len>1.e-5f&&std::abs(y)<.002f*len))return false;
  normal={x/len,0,z/len};
  return true;
 }
 uint32_t nearby(const float* p,unsigned& budget)const {
  Point n{};
  if(!upright(p,n))return 0;
  const auto pos=center(p);
  float best=inf;
  uint32_t pick=0;
  // Same draw, outward normal, plane and room-scale distance. Shortened
  // wall edges in the same draw are a better match than a different room.
  for(const auto& d:donors_) {
   if(!budget)break;
   --budget;
   if(d.normal[0]*n[0]+d.normal[2]*n[2]<.998f)continue;
   float x=d.center[0]-pos[0],z=d.center[2]-pos[2],y=d.center[1]-pos[1];
   if(std::abs(x*n[0]+z*n[2])>.006f||x*x+z*z>6.25f)continue;
   float dist=x*x+z*z+.03f*y*y;
   if(dist<best){best=dist;pick=d.face;}
  }
  return pick;
 }
 template<class Emit> static void extend(const float* raw,const float* high,float floor,uint32_t face,Emit& emit) {
  // A wall quad is two vertical triangles. Only its upper triangle has
  // two distinct XZ endpoints on top. Lift that edge, never both halves.
  for(unsigned i=0;i<3;i++){
   const unsigned j=(i+1)%3,k=(i+2)%3;
   const float* a=raw+3*i;
   const float* b=raw+3*j;
   if(std::abs(a[0]-b[0])>.0002f||std::abs(a[2]-b[2])>.0002f)continue;
   const unsigned u=a[1]>b[1]?i:j;
   const float* low0=raw+3*u;
   const float* low1=raw+3*k;
   const float* top0=high+3*u;
   const float* top1=high+3*k;
   if(lo(low0[1],low1[1])<floor+.15f)return;
   if(top0[1]>low0[1]+.0002f)emit(low0,low1,top0,face);
   if(top1[1]>low1[1]+.0002f)emit(low1,top0,top1,face);
   return;
  }
 }
public:
 template<class Find,class Emit> void append(const gather::Snapshot& g,const Key& k,Find&& find,Emit&& emit) {
  if(g.walls.empty()||g.wallChoice.size()!=g.walls.size()/3||
     g.wallBlocks.size()>g.walls.size()/9||g.floors.empty())return;
  Plane plane{};
  if(!receiver(g.floors,k,plane))return;
  const float floor=plane.y;
  unsigned restored=0;
  const auto& raised=endpoints(g,g.walls,floor,restored,selected_);
  if(!restored)return;
  unsigned budget=512*1024;
  size_t next=0;
  for(const auto& block:g.wallBlocks) {
   const size_t a=block.first,b=a+size_t(block.count);
   // Ignore overlapping or malformed ranges, including hostile counts.
   if(a<next||b>g.walls.size()/9||b<=a)continue;
   next=b;
   donors_.clear();
   for(size_t t=a;t<b;t++) {
    const auto* p=g.walls.data()+9*t;
    Point n{};
    if(!finite(p)||min3(p+1)<floor-.20f||max3(p+1)>floor+5.f||!upright(p,n))continue;
    if(const auto face=find(p))donors_.push_back({center(p),n,face});
   }
   for(size_t t=a;t<b;t++) {
    const auto* q=raised.data()+9*t;
    const auto* p=g.walls.data()+9*t;
    if(std::memcmp(q,p,9*sizeof(float))==0||!plane.b.expand(1.f).intersects(q))continue;
    if(max3(p+1)<floor-.20f) {
     emit(q,q+3,q+6,nearby(q,budget));
    } else {
     const auto face=find(p);
     if(face)extend(p,q,floor,face,emit);
    }
   }
  }
 }
};
} // namespace ts4scene::detail
