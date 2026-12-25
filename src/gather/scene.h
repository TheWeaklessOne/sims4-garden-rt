#pragma once
// CPU side of the Garden geometry sampler. No D3D / ReShade dependencies.
#include "../frame/camera.h"
#include "../actors/programs.h"
#include "../actors/outdoor.h"
#include "../actors/scenery.h"
#include "../actors/cutout.h"
#include "../dxr/dirt_pairs.h"
#include "../emission/programs.h"
#include "../glass/programs.h"
#include "../layers/weather.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace gather {
// Most triangles of moving Sims, pets and objects in one published packet.
inline constexpr size_t poseFaces=131072;
using Camera = std::array<float,72>;
struct Options {
 bool enabled = false;
 uint32_t period = 20;            // interval between capture attempts in presents
 uint32_t stationaryPeriod = 76;  // the same while the camera rests
 uint32_t parts = 4;              // Presents over which a resting view records one read, 1 = at once
 bool walls = false, statics = false, ground = false, dynamics = false;
 bool cutout = true;              // alpha mask resolved per triangle, never as a solid caster
 bool foliage = true;             // foliage geometry clipped to sampled opacity cells
 bool radiance = false;           // original material PS sampled before raster clipping
 // Furniture and props wholly beyond this distance from the camera stay out of
 // the read, and the next reads do not spend their budget on them. 0 reads all.
 float within = 0;
 bool operator==(const Options &) const = default;
};
struct Stats {
 uint32_t draws{}, submitted{}, vertices{}, selected{}, captured{}, otherDepth{}, otherCamera{};
 uint32_t topology{}, unsupported{}, overflow{}, missingVS{}, failedSO{}, alloc{}, skipped{}, invalid{}, failedQuery{}, unreadable{};
 uint32_t waits{}, outstanding{}, attempts{}, degenerate{}, moved{}, lost{};
 uint32_t readBytes{}, reservedBytes{}, age{};
 float maxError{};
 uint32_t limited{},limitedTriangles{};
 uint32_t distant{},distantTriangles{}; // left out, a read from here found them out of reach
 uint32_t treeInput{},treeKept{},treeRejected{},treeFull{};
 uint32_t alphaRecord{},alphaMiss{},alphaInput{},alphaKept{},alphaResolved{},alphaBudget{};
 uint32_t leafRecord{},leafMiss{},leafFull{},leafInput{},leafHit{},leafCut{},leafKept{},leafBudget{};
 uint32_t maskedRecord{},maskedInput{},maskedHit{},maskedCut{},maskedKept{},maskedMiss{};
 uint32_t holedHit{},holedCut{},holedKept{},holedMiss{}; // solid objects with an opacity test
 uint32_t poseCutInput{},poseCutKept{},poseCutMiss{};
 uint32_t alternateDraws{}, alternateMisses{}, alternateKnown{}, alternateVariable{}, alternateHigh{};
 uint32_t rgbRecorded{},rgbMiss{},rgbRejected{},rgbRead{},rgbFloor{},rgbWall{},rgbInvalid{},rgbBytes{};
 float maxAlternateError{};
 // Resting objects outside of this read, see keep.h: shown, of them drawn but
 // not read, given up with evidence in this read, given up for distance.
 // In doubt: shown although the read has evidence against them.
 uint32_t keptObjects{},keptTriangles{},keptMissed{},keptGone{},keptFar{},keptDoubt{};
};
struct Block {
 uint32_t vs{}, ps{}, first{}, count{}; // first and count in TRIANGLES within that class
 uint32_t draw{}; // 1-based position in the submitted, prefiltered sample
};
// Test builds only: an object which one read took out of the scene.
struct Loss {
 const char* why="";
 unsigned kind{},vs{},ps{},n{},faces{},seen{};
 std::array<float,3> lo{},hi{};
};
struct WallChoice {
 float x{},w{},cx{},cy{},cz{};
 bool operator==(const WallChoice&)const=default;
};
struct Snapshot {
 bool valid=false, idle=true, hasFloor=false;
 uint64_t epoch{}, version{}, frame{};
 double seconds{}; // of any steady clock, when the draws were recorded
 Camera camera{};
 float floorY{};
 std::vector<float> counters, floors, walls, statics, ground, dynamics, glass, roads, foliage;
 // (first triangle,count) in statics, measured emissive sections only.
 std::vector<std::pair<unsigned,unsigned>> emissive;
 // The same for static sources: neon, lamp shades, lit windows.
 std::vector<std::pair<unsigned,unsigned>> lit;
 // Plates of the building that count as statics here but as floors for a lamp.
 std::vector<std::pair<unsigned,unsigned>> slabs;
 // Per triangle, native material color in packed 0x00BBGGRR, zero = missing.
 // Empty when disabled. Available true black maps to the nearest nonzero code.
 std::vector<uint32_t> floorRGB,wallRGB;
 std::vector<Block> wallBlocks, counterBlocks, floorBlocks, glassBlocks;
 // Aligned to walls. A is derived from POSITION.w, B from POSITION.y.
 // Neither is inherently "open" or "closed". Consult wallKnown first.
 std::vector<float> wallA,wallB,wallMix;
 std::vector<uint8_t> wallKnown;
 std::vector<WallChoice> wallChoice;
 // Objects the game did not draw in this frame, but which have not moved. The
 // ranges index kept.statics. Only the ray scene reads them.
 struct Kept {
  std::vector<float> counters,statics,foliage,ground,roads,floors;
  std::vector<std::pair<unsigned,unsigned>> emissive,lit,slabs;
  bool operator==(const Kept&)const=default;
 } kept;
 // Draws of the main view without a place in this read. between = the game
 // drew it in a Present since the last read, but not in the one of this read.
 struct Missed {unsigned kind{},vs{},ps{},n{},instances{};bool between=false;};
 std::vector<Missed> missed;
 bool missedAll=false; // some draws left no row at all
 Stats stats{};
};
using Result = std::shared_ptr<const Snapshot>;

namespace detail {
enum class Kind : unsigned { None, Counter, Floor, Wall, Static, Ground, Dynamic, Glass, Cutout, Road, Masked, Leaf };
struct Type { Kind kind=Kind::None; int tex=-1; unsigned ps=0; };
inline Type shellType(unsigned code,unsigned pixel) {
 // Floors without the eye vector are plain geometry. They must not join the
 // receivers whose loss drops a whole capture.
 return code==0?Type{Kind::Wall,-1,pixel}:code==1?Type{Kind::Wall,1,pixel}:code==2?Type{Kind::Static,-1,pixel}:
        code==3?Type{Kind::Floor,4,pixel}:Type{Kind::Counter,3,pixel};
}
// Only exact VS/PS pairs. The PS hash distinguishes opaque from alpha-cut
// furniture; e.g. 13d0800b/954cb477 cannot be a solid occluder.
inline Type classify(unsigned vs,unsigned ps) {
 using K=Kind;
 // ps==0 is a registration query only. A null-PS draw must never match.
 const auto pixel=ps?ps:~0u;
 if(ts4emit::cutout(vs,ps))return {K::Masked,-1,pixel};
 if(ts4emit::screen(vs,ps))return {K::Static,3,pixel};
 if(auto q=ts4dxr::dirtGeometry(vs,ps);q.kind)
  return {q.kind==1?K::Static:q.kind==2?K::Masked:q.kind==3?K::Counter:K::Cutout,q.tex,pixel};
 if(ts4dxr::layers::weatherFloor(vs,ps))return {K::Floor,4,pixel};
 if(auto q=ts4outdoor::geometry(vs,ps);q.vs)return {q.isRoad?K::Road:K::Ground,q.tex,pixel};
 if(ts4glass::frame(vs,ps))return {K::Masked,-1,pixel};
 if(ts4glass::opaque(vs,ps))return {K::Static,-1,pixel};
 // Exact pack permutations, checked before the vertex shaders they share.
 if(ps)if(const auto* q=ts4scenery::find(vs,ps))return {K::Static,q->tex,pixel};
 if(ps)if(const auto* q=ts4scenery::shell(vs,ps))return shellType(q->code,pixel);
 if(ps)if(const auto* q=ts4cutout::find(vs,ps))return {q->plant?K::Leaf:K::Static,-1,pixel};
 // Keep the three original pairs available to the isolated replay and to
 // builds disabling the expanded actor catalogue.
 switch(vs){
  case 0x01eff601: if(!ps||ps==0xb604aaf8)return {K::Dynamic,3,0xb604aaf8};break;
  case 0x0f336a2e: if(!ps||ps==0xda3f0534)return {K::Dynamic,3,0xda3f0534};break;
  case 0xc86cf0be: if(!ps||ps==0x4763371d)return {K::Dynamic,3,0x4763371d};break;
 }
 if(auto actor=ts4actors::program(vs,ps);actor.eye>=0)return {K::Dynamic,actor.eye,pixel};
 switch(vs) {
  case 0x05a7b3de: return {K::Counter,3,0x7cedb523};
  case 0x1ab8cd6c: return {K::Floor,4,0xe78e97fa};
  case 0x51cafc9a: return {K::Floor,4,0xfecef4c1};
  case 0x06324df5: return {K::Wall,1,0xa771ae3e};
  case 0xcea485bc: return {K::Wall,1,0x1dc5c89e};
  case 0xd947a7a0: return {K::Wall,1,0xe9fb9244};
  case 0xf702609c: return {K::Wall,1,0xa03cea85};
  case 0x4e5bb1a0: return {K::Static,3,0x284540c5};
  case 0x7536992d: return {K::Static,3,0x417bb1de};
  case 0x5f3c4329: if(ps==0x1ec08261)return {K::Masked,-1,ps};return {K::Static,3,0x5b242887};
  case 0xb4978cf7: if(ps==0x16f930ee)return {K::Masked,-1,ps};return {K::Static,3,0xb3bb2916};
  case 0x41adbd40: return {K::Static,3,0x962244df};
  case 0x08f2f823: return {K::Static,-1,ps==0x99fb5515?ps:0x0479ccca};
  case 0x0977ad64: return {K::Static,-1,0x3a11f10a};
  case 0x0d87ac2e: return {K::Static,-1,0x426e7153};
  case 0x7765a27a: return {K::Static,-1,0xd759b5ba};
  case 0xb105adb6: return {K::Static,-1,0xa06af0ff};
  case 0xded9f083: return {K::Static,-1,0x6f568447};
  case 0xf2590218: return {K::Static,-1,0x8e52f6dc};
  case 0xf991e356: return {K::Ground,-1,ps==0x58a2e677?ps:0xd4b7186c};
  case 0x861a4265: return {K::Ground,-1,0xe0f59ec3};
  case 0x6e762732: if(ps==0xa705fbf9)return {K::Leaf,-1,ps};return {K::Static,-1,0x0a8530ec};
  case 0x0fd5ef02: if(ps==0x765c87f4)return {K::Leaf,-1,ps};return {K::Static,-1,0x099e9768}; // opaque wood only
  case 0xe91ba2b2: return {K::Glass,6,0x5812e746};
  case 0x13d0800b: return {K::Cutout,3,0x954cb477};
  case 0x900d7167: return {K::Road,5,0xebdc1ed6};
  case 0xdee4a4a5: return {K::Static,7,0x0b58cceb}; // floor trim
  case 0xebe94f64: return {K::Static,6,0x3d0601c5};
  case 0xb7713834: if(ps==0x2ac6ad60)return {K::Leaf,-1,ps};return {K::Static,6,0x3d0601c5};
  case 0x7aa6aad0: return {K::Static,6,0x43855a38}; // stairs
  case 0x54401386: return {K::Static,3,0x93064cd9};
  case 0x60a0c8ca: return {K::Static,6,0xfd753107};
  case 0xb493f06e: return {K::Static,6,0xfd753107}; // opaque fence variant only
  case 0x80c331e6:case 0xd5be035e:return {K::Leaf,-1,0xbb5f229b};
  case 0xc1446b24:return {K::Leaf,-1,0x2ac6ad60};
  case 0xfe1db840:return {K::Leaf,-1,ps==0xea47c780?ps:0x400b1740};
  case 0x0c99329c:return {K::Leaf,-1,ps==0xea47c780?ps:0xcc543607};
  case 0xf072dfe5: // AnimatedTree, no TEXCOORD6 in this variant
   if(ps==0xb12a781e)return {K::Leaf,-1,ps};
   return {K::Static,-1,0xceecf24f};
  case 0x02a1b9b8:return {K::Leaf,-1,0x9bfc8545};
  case 0xeb902a62:return {K::Leaf,-1,0x2515b414};
  case 0x1412489b:return {K::Leaf,-1,0x4a43fc7d};
  case 0x301f8770:
   if(ps==0x2515b414)return {K::Leaf,-1,ps};
   return {K::Static,-1,0xbceef3c3};
  // Seasonal passes only. Keep wood and opacity-cut cards distinct even
  // when the game shares their vertex program.
  case 0xfd1231df:
   if(ps==0x1044f504)return {K::Leaf,-1,ps};
   return {K::Static,-1,0x4c235627};
  case 0xa5835dc3:
   if(ps==0x47f54110)return {K::Leaf,-1,ps};
   return {K::Static,-1,0x2719df83};
  case 0x4583067f:return {K::Leaf,-1,0x5d062176};
  case 0xf17363be:return {K::Static,-1,0xafb68498};
  case 0xda87f255:return {K::Leaf,-1,0x45eecc23};
  case 0xe6592d56:return {K::Leaf,-1,0xb4bfc811};
  case 0x46fce724:return {K::Leaf,-1,ps==0x916f889e?ps:0x83a6d12a};
  case 0x7f8f22f2:
   if(ps==0xbc4dbefa)return {K::Leaf,-1,ps};
   return {K::Static,-1,0x040e402d};
  case 0x5020ffb3:return {K::Leaf,-1,0x7b376733};
  case 0x7cf652af:return {K::Leaf,-1,0x467bc591};
  case 0x9a55fea6:return {K::Leaf,-1,0x57018552};
  case 0xed0376e9:return {K::Leaf,-1,0xf149a11e};
  case 0x2478f985:return {K::Leaf,-1,ps==0xa705fbf9?ps:0x5d9d1c6a};
  case 0xe9d9d6b4:return {K::Leaf,-1,ps==0x2ac6ad60?ps:0xa89feb2d};
  default:
   if(const auto* q=ps?nullptr:ts4scenery::find(vs,0))return {K::Static,q->tex,pixel};
   if(const auto* q=ps?nullptr:ts4scenery::shell(vs,0))return shellType(q->code,pixel);
   if(!ps&&ts4cutout::program(vs))return {K::Static,-1,pixel};
   return {};
 }
}
inline bool select(Type t,unsigned ps,const Options& o) {
 if (t.kind==Kind::None||ps!=t.ps||!o.enabled) return false;
 if (t.kind==Kind::Dynamic) return o.dynamics;
 if (t.kind==Kind::Counter||t.kind==Kind::Floor) return true;
 if (t.kind==Kind::Glass)return o.walls;
 if (t.kind==Kind::Cutout||t.kind==Kind::Masked)return o.statics&&o.cutout;
 if (t.kind==Kind::Leaf)return o.statics&&o.foliage;
 return t.kind==Kind::Wall?o.walls : t.kind==Kind::Static?o.statics : o.ground;
}
inline bool sameCamera(const Camera& a,const Camera& b) {
 // Only projection and camera position. Some unused b2 fields can be NaN.
 for (unsigned i=0;i<36;i++) if(i!=3 &&
      !(std::abs(a[i]-b[i])<=1.e-6f*(1.f+std::abs(b[i]))))return false;
 return true;
}
inline bool cameraCut(const Camera& a,const Camera& b) {
 double dist2=0, cosine=0;
 for(unsigned i=0;i<3;i++) {
  double d=double(a[i])-b[i];
  dist2+=d*d;
  cosine+=double(a[32+i])*b[32+i];
 }
 return dist2>16.0||cosine<0.7;
}
inline bool steadyView(const Camera& a,const Camera& b) {
 // Ignore numerical noise of a paused camera but keep camera motion,
 // aspect, zoom and projection changes responsive.
 for(unsigned i=0;i<3;i++)if(!(std::abs(a[i]-b[i])<=.001f))return false;
 for(unsigned i=20;i<36;i++)if(!(std::abs(a[i]-b[i])<=.00005f))return false;
 return true;
}
// Solve original local-to-clip X,Y,W for world coordinates. Clip Z in
// several TS4 shaders includes a raster-only bias, so never invert it.
struct Inverse {
 Camera cam{};
 double inv[3][3]{};
 bool prepare(const Camera& c) {
  if(!ts4_valid(c.data()))return false;
  cam=c;
  const float *a=c.data()+20,*b=a+4,*w=a+12;
  auto cross=[](const float* p,const float* q,double* out) {
   for(unsigned i=0;i<3;i++) {
    unsigned j=(i+1)%3,k=(i+2)%3;
    out[i]=double(p[j])*q[k]-double(p[k])*q[j];
   }
  };
  cross(b,w,inv[0]);cross(w,a,inv[1]);cross(a,b,inv[2]);
  const double det=a[0]*inv[0][0]+a[1]*inv[0][1]+a[2]*inv[0][2];
  if(!(std::abs(det)>1.e-7))return false;
  for(auto& col:inv)for(double& d:col)d/=det;
  return true;
 }
 bool vertex(const float *v,bool witness,float *xyz,Stats& stats) const {
  if (!std::isfinite(v[2])) return false;
  const double u=double(v[0])-cam[23], t=double(v[1])-cam[27], w=double(v[3])-cam[35];
  for(unsigned i=0;i<3;i++){
   double rel=inv[0][i]*u+inv[1][i]*t+inv[2][i]*w;
   if(!(std::abs(rel)<8192.))return false;
   if(witness) {
    // Primary source is the VS eye vector before shadow bias. The
    // independent check also rejects mirrored or stale transforms.
    double err=std::abs(rel+v[4+i]);
    if(!(err<0.002+0.00001*std::abs(rel)))return false;
    stats.maxError=(std::max)(stats.maxError,float(err));
    rel=-double(v[4+i]);
   }
   xyz[i]=float(cam[i]+rel);
  }
  return true;
 }
};
inline std::vector<float>& array(Snapshot& s,Kind k) {
 if(k==Kind::Counter)return s.counters;
 if(k==Kind::Floor)return s.floors;
 if(k==Kind::Wall)return s.walls;
 if(k==Kind::Ground)return s.ground;
 if(k==Kind::Dynamic)return s.dynamics;
 if(k==Kind::Glass)return s.glass;
 if(k==Kind::Road)return s.roads;
 return s.statics;
}
inline bool append(Snapshot& s,const Inverse& inv,Kind k,unsigned vs,unsigned ps,
                   const float* p,unsigned n,unsigned stride,bool witness,unsigned draw=0) {
 if(!p||k==Kind::None||k==Kind::Cutout||k==Kind::Leaf||k==Kind::Masked||n==0||n%3||stride<(witness?7u:4u))return false;
 auto& a=array(s,k);
 const auto start=a.size();
 a.resize(start+size_t(n)*3);
 for(unsigned i=0;i<n;++i) {
  if(!inv.vertex(p+size_t(i)*stride,witness,a.data()+start+i*3,s.stats)) {
   a.resize(start);
   return false;
  }
 }
 if(k==Kind::Wall||k==Kind::Counter||k==Kind::Floor||k==Kind::Glass) {
  auto& v=k==Kind::Wall?s.wallBlocks:k==Kind::Floor?s.floorBlocks:k==Kind::Glass?s.glassBlocks:s.counterBlocks;
  v.push_back({vs,ps,static_cast<uint32_t>(start/9),n/3,draw});
 }
 s.stats.vertices+=n;
 ++s.stats.captured;
 return true;
}
// Find the horizontal plane with largest submitted XZ area. This is only
// an estimate for multistorey lots (consumers may select a different plane).
inline void floorPlane(Snapshot& s) {
 struct Plane {double height, area;};
 std::vector<Plane> planes;
 s.hasFloor=false;s.floorY=0;
 double best=0;
 for(size_t i=0;i+9<=s.floors.size();i+=9) {
  const float* p=s.floors.data()+i;
  if (std::abs(p[1]-p[4])>0.002f||std::abs(p[1]-p[7])>0.002f)continue;
  double area=std::abs(double(p[3]-p[0])*(p[8]-p[2])-double(p[6]-p[0])*(p[5]-p[2]));
  if(!(area>1.e-7))continue;
  double y=(double(p[1])+p[4]+p[7])/3;
  auto it=std::find_if(planes.begin(),planes.end(),[&](Plane a){return std::abs(y-a.height)<0.002;});
  if(it==planes.end()){
   if (planes.size()>=256)continue;
   planes.push_back({y,0});it=planes.end()-1;
  }
  it->area+=area;
  if(it->area>best){s.floorY=float(it->height);s.hasFloor=true;best=it->area;}
 }
}
inline bool similarColors(const std::vector<uint32_t>& a,const std::vector<uint32_t>& b){
 if(a.size()!=b.size())return false;
 for(size_t i=0;i<a.size();++i){
  if(a[i]==b[i])continue;
  if(!a[i]||!b[i])return false;
  for(unsigned j=0;j<24;j+=8)if(std::abs(int(a[i]>>j&255)-int(b[i]>>j&255))>2)return false;
 }
 return true;
}
// WallFill searches for a donor only within the contiguous range of the
// current wall. Splitting a draw can therefore invalidate a donor without
// changing any position, color or endpoint. The draw number is not identity.
inline bool sameWallRanges(const std::vector<Block>& a,const std::vector<Block>& b){
 return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin(),[](const Block& x,const Block& y){
  return x.first==y.first&&x.count==y.count;
 });
}
inline bool equivalent(const Snapshot& a,const Snapshot& b) {
 auto eq=[](const auto& x,const auto& y) {
  if(x.size()!=y.size())return false;
  if(x.empty()||std::memcmp(x.data(),y.data(),x.size()*sizeof(float))==0)return true;
  // Never infer identity from bounds / draw number alone.
  for(size_t i=0;i<x.size();i++)if(std::abs(x[i]-y[i])>0.0002f)return false;
  return true;
 };
 if(a.valid!=b.valid||a.epoch!=b.epoch)return false;
 return eq(a.counters,b.counters)&&eq(a.floors,b.floors)&&eq(a.walls,b.walls)&&
        eq(a.statics,b.statics)&&a.emissive==b.emissive&&a.lit==b.lit&&a.slabs==b.slabs&&a.kept==b.kept&&
        eq(a.ground,b.ground)&&eq(a.dynamics,b.dynamics)&&eq(a.glass,b.glass)&&eq(a.roads,b.roads)&&
        eq(a.foliage,b.foliage)&&similarColors(a.floorRGB,b.floorRGB)&&similarColors(a.wallRGB,b.wallRGB)&&
        sameWallRanges(a.wallBlocks,b.wallBlocks)&&a.wallKnown==b.wallKnown&&a.wallChoice==b.wallChoice&&
        eq(a.wallA,b.wallA)&&eq(a.wallB,b.wallB)&&eq(a.wallMix,b.wallMix);
}
} // namespace detail
} // namespace gather
#include "../actors/clip.h"
