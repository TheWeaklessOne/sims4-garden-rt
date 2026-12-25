#pragma once
#include "scene.h"
#include "screen_walls.h"
#include <atomic>
#include <memory>

// Primary rays use the actual visible surfaces. Optional missing wall
// segments have their own secondary-ray tag and never replace the originals.
namespace ts4scene {
struct ScreenScene {
 std::vector<float> xyz;
 std::vector<uint32_t> tags; // low byte: 1 floor,2 wall,3 counter,4 static,5 terrain,6 moving,7 road,8 foliage,9 wall fill
 // High 24 bits: 1/2 = measured 0xBBGGRR, 9 = 1-based donor index.
 // Static 4 uses bit 8 for a changing display: only current color is safe.
 // Zero means unavailable. Other classes have no payload.
 uint64_t version{},staticVersion{};
 uint32_t staticTriangles{};
 bool valid=false;
 const char* error="new";
 uint32_t removed{},duplicates{},truncated{},restored{},donors{};
 uint32_t paintedFloors{},paintedWalls{},colorConflicts{};
 // One entry per static face: 1 = same index, tag and nine floats as in
 // static version keepFrom. Empty without a predecessor in the same epoch.
 std::vector<uint32_t> keep;
 uint64_t keepFrom{};
 uint32_t kept{};
};
class ScreenBuilder {
 friend class AsyncScreenBuilder;
 // A dense foliage packet can coexist with a complete skin stream. Keep a
 // separate 65,536-triangle allowance for poses under the 262,144-face DXR cap.
 // Both parts always fit together, moving geometry never takes room from the lot.
 static constexpr size_t maxCombined=detail::maxOutput+gather::poseFaces;
 static_assert(maxCombined<=262144); // limit of the DXR face range
 struct Key {
  uint64_t version{},epoch{};
  float x{},y{},z{},radius{};
  bool recover{};
  std::array<int,6> camera{};
  uint8_t rgbMask{};
  std::array<float,4> clipBox()const{return {x,y,z,radius};}
  bool operator==(const Key&)const=default;
 };
 Key last_{};
 ScreenScene out_,combined_;
 uint64_t poseVersion_=0;
 std::array<float,4> poseClip_{};
 bool moving_=false;
 uint64_t serial_{};
 // Builders which can replace each other draw versions from one counter.
 // Equal static versions then always mean the same bytes.
 std::shared_ptr<std::atomic<uint64_t>> domain_;
 uint64_t next()noexcept{return domain_?domain_->fetch_add(1,std::memory_order_relaxed)+1:++serial_;}
 std::vector<detail::Caster> rows_;
 std::vector<float> draft_;
 std::vector<uint32_t> tags_;
 std::vector<uint32_t> destination_;
 std::vector<uint8_t> occupied_;
 detail::GeometryIndex index_;
 detail::WallFill fill_;
 // A clipped floor, a reordered wall or a single replaced object must not
 // renumber every unrelated triangle following it. This runs only after
 // the normal equivalence check has found a real change in the same epoch.
 // GeometryIndex uniquely identifies a two-sided triangle by all 9 floats.
 // It still names the current draft. Do not edit rows_ while remapping.
 bool preserveIds() {
  const size_t n=tags_.size(),common=(std::min)(out_.tags.size(),n);
  if(!common||n<2||!std::memcmp(out_.xyz.data(),draft_.data(),common*9*sizeof(float)))return false;
  destination_.assign(n,0); // draft face -> final 1-based ID
  occupied_.assign(n,0);
  bool moved=false;
  size_t predicted=0;
  for(size_t old=0;old<common;++old){
   const auto* prior=out_.xyz.data()+old*9;
   // A changing draw near the beginning usually shifts long contiguous
   // ranges. Predict the next source before doing a random-access lookup.
   size_t src=predicted;
   if(src>=n||!detail::equalBits(prior,draft_.data()+src*9)){
    // Swaying foliage misses for thousands of faces in a row.
    if(old+8<common)index_.prefetch(detail::GeometryIndex::hash(prior+8*9));
    detail::Triangle before{};
    std::memcpy(&before,prior,sizeof(before));
    const auto id=index_.slot(rows_,before);
    if(!id)continue;
    src=id-1;
   }
   predicted=src+1;
   // Keep the geometric ID when paint changes. Probe acceptance separately
   // requires an exact match of the entire tag, including all payload bits.
   if(((tags_[src]^out_.tags[old])&255u)||destination_[src])continue;
   occupied_[old]=1;
   destination_[src]=uint32_t(old+1);
   moved|=src!=old;
  }
  if(!moved)return false;
  size_t next=0;
  for(auto& id:destination_)if(!id){
   while(next<n&&occupied_[next])++next;
   if(next==n)return false;
   id=uint32_t(++next);
  }
  out_.xyz.resize(draft_.size());
  out_.tags.resize(n);
  out_.keep.assign(n,0);out_.kept=0;
  for(size_t src=0;src<n;++src){
   const auto dst=destination_[src]-1u;
   auto tag=tags_[src];
   if((tag&255u)==9u && (tag>>8)){
    const auto donor=tag>>8;
    tag=9u|((donor<=n&&(tags_[donor-1]&255u)==2u?destination_[donor-1]:0u)<<8);
   }
   if(occupied_[dst]&&out_.tags[dst]==tag){out_.keep[dst]=1;++out_.kept;}
   out_.tags[dst]=tag;
   // A pinned row already contains these exact nine floats. Both sides
   // were canonicalized (finite values, signed zero folded) before lookup.
   if(!occupied_[dst])std::memcpy(out_.xyz.data()+9*dst,draft_.data()+9*src,9*sizeof(float));
  }
  return true;
 }
 const ScreenScene& fail(const char* why)noexcept{
  last_={};out_.valid=false;out_.version=out_.staticVersion=0;out_.staticTriangles=0;
  out_.xyz.clear();out_.tags.clear();out_.error=why;
  out_.keep.clear();out_.keepFrom=0;out_.kept=0;
  moving_=false;poseVersion_=0;
  return out_;
 }
 // Continue the face order of a packet published by another builder of the
 // same epoch. The next process() still derives all geometry from its input.
 void resume(const ScreenScene& prior,uint64_t epoch){
  fail("resume");
  const size_t n=prior.staticTriangles;
  if(!prior.valid||prior.tags.size()<n||prior.xyz.size()<n*9)return;
  out_.tags.assign(prior.tags.begin(),prior.tags.begin()+n);
  out_.xyz.assign(prior.xyz.begin(),prior.xyz.begin()+n*9);
  out_.staticTriangles=uint32_t(n);
  out_.version=out_.staticVersion=prior.staticVersion;
  out_.valid=true;last_.epoch=epoch;
 }
 ScreenScene take()noexcept{
  ScreenScene result=std::move(out_);
  fail("handoff");
  return result;
 }
 static const char* describe(const gather::Snapshot& g,float radius,bool recover,Key& k,detail::Key& room) {
  if(!g.valid||g.idle||!(radius>=8&&radius<=64))return "capture";
  for(int i=0;i<3;i++)if(!detail::sane(g.camera[i]))return "eye";
  const auto tile=[](float v){return std::round(v/8.f)*8.f;};
  k={g.version,g.epoch,tile(g.camera[0]),tile(g.camera[1]),tile(g.camera[2]),radius,recover};
  if(!g.floorRGB.empty()&&g.floors.size()%9==0&&g.floorRGB.size()==g.floors.size()/9)k.rgbMask|=1;
  if(!g.wallRGB.empty()&&g.walls.size()%9==0&&g.wallRGB.size()==g.walls.size()/9)k.rgbMask|=2;
  if(!g.emissive.empty()||!g.lit.empty()||!g.slabs.empty()||
     !g.kept.emissive.empty()||!g.kept.lit.empty()||!g.kept.slabs.empty())k.rgbMask|=4;
  // The cutaway reconstruction chooses a floor using the camera direction
  // and a finer position grid. A valid static capture may retain its version
  // across a camera turn with exactly the same submitted geometry.
  if(recover&&!g.wallChoice.empty()) {
   if(room.set(g))k.camera=room.camera;
   else k.recover=false;
  }
  return nullptr;
 }
 // Replaces everything behind the static prefix. The previous pose is still
 // there, so the arrays only grow and are not cleared first.
 static void replacePose(ScreenScene& dest,const Key& k,const std::vector<float>& dynamic) {
  const float radius=k.radius;
  const detail::Bounds bounds{k.x-radius,k.z-radius,k.x+radius,k.z+radius};
  const detail::TriangleFilter filter(bounds,k.y-radius,k.y+radius);
  const size_t base=dest.staticTriangles,room=maxCombined-base,faces=dynamic.size()/9,most=base+(std::min)(faces,room);
  if(dest.tags.size()<most)dest.tags.resize(most);
  if(dest.xyz.size()<most*9)dest.xyz.resize(most*9);
  const auto* p=dynamic.data();
  auto* out=dest.xyz.data()+base*9;
  size_t used=0;
  for(size_t i=0;i<faces;++i,p+=9){
   if(!filter.accepts(p)){++dest.removed;continue;}
   if(used==room){dest.truncated+=uint32_t(faces-i);break;}
   std::memcpy(out+used*9,p,9*sizeof(float));++used;
  }
  std::fill_n(dest.tags.data()+base,used,6u);
  dest.tags.resize(base+used);dest.xyz.resize((base+used)*9);
 }
 const ScreenScene& process(const gather::Snapshot& g,float radius,bool recover) {
  Key k{};detail::Key room{};
  if(const auto why=describe(g,radius,recover,k,room))return fail(why);
  if(out_.valid&&k.version&&k==last_)return out_;
  rows_.clear();draft_.clear();tags_.clear();
  out_.removed=out_.duplicates=out_.truncated=0;
  out_.restored=out_.donors=0;
  out_.paintedFloors=out_.paintedWalls=out_.colorConflicts=0;
  size_t total=0;
  const detail::Bounds bounds{k.x-radius,k.z-radius,k.x+radius,k.z+radius};
  const detail::TriangleFilter filter(bounds,k.y-radius,k.y+radius);
  using Ranges=std::vector<std::pair<unsigned,unsigned>>;
  static const Ranges plain;
  auto add=[&](const std::vector<float>& src,uint8_t tag,const Ranges& screens,const Ranges& lights,const Ranges& slabs){
   if(src.size()%9||src.size()/9>detail::maxInput-total)return false;
   const auto* colors=tag==1&&(k.rgbMask&1)?g.floorRGB.data():
                      tag==2&&(k.rgbMask&2)?g.wallRGB.data():nullptr;
   // Display masks index *source* triangles, before clipping, nearest
   // selection and deduplication. Never transfer an invalid range to a
   // different wall or prop. Bad metadata does not discard the geometry.
   size_t displayCount=screens.size(),display=0,limit=0;
   for(size_t j=0;j<displayCount;++j){
    const auto [first,count]=screens[j];
    if(!count||first<limit||first>src.size()/9||count>src.size()/9-first){displayCount=0;break;}
    limit=size_t(first)+count;
   }
   size_t litCount=lights.size(),lit=0;
   limit=0;
   for(size_t j=0;j<litCount;++j){
    const auto [first,count]=lights[j];
    if(!count||first<limit||first>src.size()/9||count>src.size()/9-first){litCount=0;break;}
    limit=size_t(first)+count;
   }
   size_t slabCount=slabs.size(),slab=0;
   limit=0;
   for(size_t j=0;j<slabCount;++j){
    const auto [first,count]=slabs[j];
    if(!count||first<limit||first>src.size()/9||count>src.size()/9-first){slabCount=0;break;}
    limit=size_t(first)+count;
   }
   total+=src.size()/9;
   for(size_t i=0;i<src.size();i+=9) {
    auto p=src.data()+i;
    detail::Caster row;
    if(!filter(p,row.shape)||(tag==2&&(detail::min3(p+1)<k.y-radius||
                 detail::max3(p+1)-detail::min3(p+1)>12.f))) {
     ++out_.removed;continue;
    }
    uint32_t payload=colors?colors[i/9]:0;
    if(display<displayCount){
     const auto triangle=i/9;
     while(display<displayCount && triangle>=size_t(screens[display].first)+screens[display].second)++display;
     if(display<displayCount && triangle>=screens[display].first)payload=1;
    }
    if(lit<litCount&&!payload){
     const auto triangle=i/9;
     while(lit<litCount && triangle>=size_t(lights[lit].first)+lights[lit].second)++lit;
     if(lit<litCount && triangle>=lights[lit].first)payload=2;
    }
    if(slab<slabCount&&!payload){
     const auto triangle=i/9;
     while(slab<slabCount && triangle>=size_t(slabs[slab].first)+slabs[slab].second)++slab;
     if(slab<slabCount && triangle>=slabs[slab].first)payload=3;
    }
    row.tag=tag|(payload<=0x00ffffffu?payload<<8:0u);
    rows_.push_back(row);
   }
   return true;
  };
  if(!add(g.floors,1,plain,plain,plain)||!add(g.walls,2,plain,plain,plain)||!add(g.counters,3,plain,plain,plain)||
     !add(g.statics,4,g.emissive,g.lit,g.slabs)||!add(g.roads,7,plain,plain,plain)||!add(g.ground,5,plain,plain,plain)||
     !add(g.foliage,8,plain,plain,plain))return fail("length");
  // Objects which rest out of view. They never cost the scene itself.
  add(g.kept.counters,3,plain,plain,plain);add(g.kept.statics,4,g.kept.emissive,g.kept.lit,g.kept.slabs);add(g.kept.foliage,8,plain,plain,plain);
  add(g.kept.roads,7,plain,plain,plain);add(g.kept.ground,5,plain,plain,plain);add(g.kept.floors,1,plain,plain,plain);
  if(rows_.empty())return fail("empty");
  if(rows_.size()>detail::maxOutput){
   // Deterministic nearest selection, with a bias for walls and furniture.
   // To the nearest point of the bounds. The middle of a plate which reaches
   // under the camera can be hundreds of meters away.
   auto score=[&](const detail::Caster& a){
    const auto& t=a.shape;
    const auto away=[&](size_t axis,float at){
     return (std::max)({0.f,(std::min)({t[0][axis],t[1][axis],t[2][axis]})-at,at-(std::max)({t[0][axis],t[1][axis],t[2][axis]})});
    };
    const float x=away(0,k.x),z=away(2,k.z);
    return (x*x+z*z)*(a.kind()==2||a.kind()==3?.5f:1.f);
   };
   std::nth_element(rows_.begin(),rows_.begin()+detail::maxOutput,rows_.end(),[&](const auto& a,const auto& b){
    const float x=score(a),y=score(b);
    if(x!=y)return x<y;
    return detail::before(a,b);
   });
   out_.truncated=uint32_t(rows_.size()-detail::maxOutput);
   rows_.resize(detail::maxOutput);
  }
  const size_t extra=k.recover&&!g.wallChoice.empty()?(std::min)(detail::maxOutput-rows_.size(),2*(g.walls.size()/9)):0;
  const size_t capacity=rows_.size()+extra;
  index_.init(capacity);
  draft_.reserve(capacity*9);tags_.reserve(capacity);
  rows_.reserve(capacity);
  // Compact in place. The hash now maps canonical triangles directly to
  // 1-based output face IDs even when the source has duplicate packets.
  std::vector<uint32_t> conflicts;
  auto append=[&](size_t dst,uint32_t tag,uint64_t hash){
   auto& item=rows_[dst];
   if(!index_.insert(rows_,item,hash)){
    ++out_.duplicates;
    // The screen and its animated overlay can have identical triangles.
    // Either order must disable stale probes on the coincident static face.
    if(tag==0x104u){
     const auto old=index_.slot(rows_,item.shape)-1;
     if(tags_[old]==4u)tags_[old]=tag;
    }
    // Missing samples can borrow a measured value from the exact same
    // surface class. Opposing coincident walls with conflicting colors
    // have no unambiguous single result for two-sided traversal.
    if((tag>>8)&&(item.kind()==1||item.kind()==2)){
     const auto old=index_.slot(rows_,item.shape)-1;
     auto& result=tags_[old];
     if((result&255u)==item.kind()){
      if(!(result>>8))result=tag;
      else if(result!=tag)conflicts.push_back(old);
     }
    }
    return false;
   }
   const float* corner=item.shape[0].data();
   draft_.insert(draft_.end(),corner,corner+9);
   tags_.push_back(tag);
   return true;
  };
  // Compaction never moves a row past its own source position, so the
  // hashes of the next rows stay valid.
  std::array<uint64_t,16> hashes{};
  const size_t inputs=rows_.size();
  for(size_t src=0;src<(std::min)(inputs,hashes.size());++src)
   index_.prefetch(hashes[src]=detail::GeometryIndex::hash(&rows_[src].shape));
  for(size_t src=0;src<rows_.size();src++) {
   const auto dst=tags_.size();
   const auto hash=hashes[src%hashes.size()];
   if(const auto ahead=src+hashes.size();ahead<inputs)
    index_.prefetch(hashes[src%hashes.size()]=detail::GeometryIndex::hash(&rows_[ahead].shape));
   if(dst!=src)rows_[dst]=rows_[src];
   append(dst,rows_[dst].tag,hash);
  }
  rows_.resize(tags_.size());
  for(auto id:conflicts)if(tags_[id]>>8){
   tags_[id]&=255u;
   ++out_.colorConflicts;
  }
  if(k.rgbMask&3)for(auto tag:tags_)if(tag>>8){
   if((tag&255u)==1u)++out_.paintedFloors;
   if((tag&255u)==2u)++out_.paintedWalls;
  }
  if(extra) {
   auto find=[&](const float* p) {
    const uint32_t f=index_.slot(rows_,detail::canonical(p));
    return f&&(tags_[f-1]&255u)==2?f:0u;
   };
   auto emit=[&](const float* a,const float* b,const float* c,uint32_t face) {
    if(rows_.size()>=capacity){++out_.truncated;return;}
    const float p[]={a[0],a[1],a[2],b[0],b[1],b[2],c[0],c[1],c[2]};
    if(!detail::finite(p)||detail::degenerate(p)||!bounds.intersects(p)||
       detail::min3(p+1)<k.y-radius||detail::max3(p+1)>k.y+radius)return;
    rows_.push_back({detail::canonical(p),9});
    if(!append(rows_.size()-1,9u|(face<<8),detail::GeometryIndex::hash(&rows_.back().shape))){rows_.pop_back();return;}
    ++out_.restored;
    if(face)++out_.donors;
   };
   fill_.append(g,room,find,emit);
  }
  // An unchanged version always refers to the previous exact byte sequence.
  if(!out_.valid||k.epoch!=last_.epoch||draft_.size()!=out_.xyz.size()||
     ((tags_!=out_.tags||!detail::same(draft_,out_.xyz))&&!index_.covers(rows_,out_.xyz,&out_.tags,&tags_))){
   const bool chain=out_.valid&&k.epoch==last_.epoch;
   out_.keepFrom=chain?out_.staticVersion:0;
   if(!chain||!preserveIds()){
    out_.xyz.swap(draft_);out_.tags.swap(tags_);
    out_.keep.clear();out_.kept=0;
    if(chain){
     const size_t n=out_.tags.size(),common=(std::min)(n,tags_.size());
     out_.keep.assign(n,0);
     for(size_t i=0;i<common;++i)if(out_.tags[i]==tags_[i]&&
        detail::equalBits(out_.xyz.data()+9*i,draft_.data()+9*i)){out_.keep[i]=1;++out_.kept;}
    }
   }
   out_.version=next();
   out_.staticVersion=out_.version;out_.staticTriangles=uint32_t(out_.tags.size());
  }
  out_.valid=true;out_.error="ok";last_=k;return out_;
 }
public:
 const ScreenScene& update(const gather::Snapshot& s,float radius=48.f,const gather::Snapshot* moving=nullptr,bool recover=false)noexcept{
  try{
   const auto& base=process(s,radius,recover);
   const auto* poses=detail::moving(s,moving);
   if(!base.valid||!poses||poses->dynamics.size()%9||poses->dynamics.size()/9>detail::maxInput){
    if(moving_&&base.valid)out_.version=next();
    moving_=false;return out_;
   }
   const auto version=poses->version?poses->version:poses->frame;
   combined_.duplicates=base.duplicates;combined_.restored=base.restored;combined_.donors=base.donors;
   combined_.paintedFloors=base.paintedFloors;combined_.paintedWalls=base.paintedWalls;
   combined_.colorConflicts=base.colorConflicts;
   // The static prefix may remain byte-identical across a tile boundary
   // even though the same pose now has a different visible suffix.
   if(moving_&&version&&poseVersion_==version&&combined_.staticVersion==base.staticVersion&&
      poseClip_==last_.clipBox())return combined_;
   if(!moving_||combined_.staticVersion!=base.staticVersion)combined_=base;
   combined_.removed=base.removed;combined_.truncated=base.truncated;
   replacePose(combined_,last_,poses->dynamics);
   combined_.version=next();poseVersion_=version;poseClip_=last_.clipBox();moving_=true;return combined_;
  }catch(...){return fail("exception");}
 }
 void reset()noexcept{fail("reset");}
 void share(const std::shared_ptr<std::atomic<uint64_t>>& counter)noexcept{domain_=counter;}
};
} // namespace ts4scene
