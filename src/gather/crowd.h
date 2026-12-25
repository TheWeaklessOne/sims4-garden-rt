#pragma once
// Moving geometry of many Sims. A fast decode of captured vertices, recycled
// storage, and a stable choice of whole Sims when a party exceeds the budget.
#include "scene.h"
#include <emmintrin.h>
#include <mutex>

namespace gather::detail {
// Same answers as Inverse::vertex with a witness, for a whole draw. Clear cases
// are decided in float, a doubtful vertex goes through the exact test.
inline bool poseVertices(const Inverse& inv,const float* p,unsigned n,unsigned stride,float* out,Stats& stats){
 const auto& c=inv.cam;
 const __m128 origin=_mm_setr_ps(c[23],c[27],0,c[35]),eye=_mm_setr_ps(c[0],c[1],c[2],0);
 __m128 axis[3];
 for(unsigned i=0;i<3;++i)axis[i]=_mm_setr_ps(float(inv.inv[i][0]),float(inv.inv[i][1]),float(inv.inv[i][2]),0);
 const __m128 sign=_mm_set1_ps(-0.f),reach=_mm_set1_ps(4096.f),slack=_mm_set1_ps(.001f),scale=_mm_set1_ps(.000005f),
              finite=_mm_set1_ps(3.e38f);
 __m128 worst=_mm_setzero_ps();
 for(unsigned i=0;i<n;++i,p+=stride,out+=3){
  const __m128 raw=_mm_loadu_ps(p),clip=_mm_sub_ps(raw,origin);
  __m128 e=_mm_loadu_ps(p+3); // w, eye vector
  e=_mm_shuffle_ps(e,e,_MM_SHUFFLE(0,3,2,1));
  const __m128 rel=_mm_add_ps(_mm_add_ps(_mm_mul_ps(axis[0],_mm_shuffle_ps(clip,clip,0x00)),
                                         _mm_mul_ps(axis[1],_mm_shuffle_ps(clip,clip,0x55))),
                              _mm_mul_ps(axis[2],_mm_shuffle_ps(clip,clip,0xff)));
  const __m128 err=_mm_andnot_ps(sign,_mm_add_ps(rel,e)),size=_mm_andnot_ps(sign,rel);
  const __m128 good=_mm_and_ps(_mm_and_ps(_mm_cmplt_ps(size,reach),_mm_cmplt_ps(err,_mm_add_ps(slack,_mm_mul_ps(scale,size)))),
                               _mm_cmplt_ps(_mm_andnot_ps(sign,_mm_shuffle_ps(raw,raw,0xaa)),finite));
  if((_mm_movemask_ps(good)&7)!=7){
   if(!inv.vertex(p,true,out,stats))return false;
   continue;
  }
  worst=_mm_max_ps(worst,err);
  const __m128 xyz=_mm_sub_ps(eye,e);
  _mm_storel_pi(reinterpret_cast<__m64*>(out),xyz);
  _mm_store_ss(out+2,_mm_shuffle_ps(xyz,xyz,2));
 }
 alignas(16) float w[4];_mm_store_ps(w,worst);
 stats.maxError=(std::max)(stats.maxError,(std::max)(w[0],(std::max)(w[1],w[2])));
 return true;
}
// Every packet is a new Snapshot. Its megabytes come back here when the last
// reader drops it, so that a crowd does not fault in fresh pages every frame.
class PoseStore {
 std::mutex lock_;
 std::vector<float> spare_;
public:
 std::vector<float> take()noexcept{std::lock_guard l(lock_);return std::exchange(spare_,{});}
 void give(std::vector<float>&& v)noexcept{
  std::vector<float> old;
  std::lock_guard l(lock_);
  if(v.capacity()>spare_.capacity()){old.swap(spare_);spare_.swap(v);}
 }
 static std::shared_ptr<Snapshot> snapshot(const std::shared_ptr<PoseStore>& store){
  return {new Snapshot,[store](Snapshot* s){store->give(std::move(s->dynamics));delete s;}};
 }
};
struct PosePart {size_t first{},count{};float lo[3]{},hi[3]{};}; // triangles of one draw
// Shows everybody up to Limit. Above it whole Sims stay out, the farthest first.
// The only memory is who stays out. Between Limit and poseFaces nothing changes,
// and a hidden Sim comes back when it fits below Limit or is clearly nearer.
class Crowd {
 struct Hidden {float at[3];size_t count;};
 struct Group {float lo[3],hi[3],rank{};size_t count{};bool hidden{},kept{};
  float at(int k)const{return .5f*(lo[k]+hi[k]);}};
 std::vector<Hidden> hidden_;
 std::vector<Group> groups_;
 std::vector<unsigned> parent_,order_;
 static void measure(const float* v,PosePart& part){
  __m128 lo=_mm_set1_ps(3.e38f),hi=_mm_set1_ps(-3.e38f);
  // The last vertex is read through its predecessor, never past the array.
  const auto* p=v+part.first*9;const size_t n=part.count*3;
  for(size_t i=0;i+1<n;++i){const auto q=_mm_loadu_ps(p+i*3);lo=_mm_min_ps(lo,q);hi=_mm_max_ps(hi,q);}
  const auto* end=p+(n-1)*3;const auto q=_mm_setr_ps(end[0],end[1],end[2],0);
  lo=_mm_min_ps(lo,q);hi=_mm_max_ps(hi,q);
  alignas(16) float a[4],b[4];_mm_store_ps(a,lo);_mm_store_ps(b,hi);
  for(int k=0;k<3;++k){part.lo[k]=a[k];part.hi[k]=b[k];}
 }
 // Shoes, legs, body and hair of one Sim share a good part of their boxes,
 // standing or lying. Neighbours only touch with their arms.
 static bool together(const PosePart& a,const PosePart& b){
  float shared=1,va=1,vb=1;
  for(int k=0;k<3;++k){
   const float side=(std::min)(a.hi[k],b.hi[k])-(std::max)(a.lo[k],b.lo[k])+.02f;
   if(side<=0)return false;
   shared*=side;va*=a.hi[k]-a.lo[k]+.02f;vb*=b.hi[k]-b.lo[k]+.02f;
  }
  return shared>=.12f*(std::min)(va,vb);
 }
 unsigned root(unsigned i){while(parent_[i]!=i)i=parent_[i]=parent_[parent_[i]];return i;}
 // Whole units in the order of order_, as many as fit.
 size_t fill(const std::vector<PosePart>& parts){
  size_t used=0;
  for(const auto i:order_)if((groups_[i].kept=used+parts[i].count<=poseFaces))used+=parts[i].count;
  return used;
 }
public:
 static constexpr size_t Limit=poseFaces/10*9;
 static constexpr float Step=.75f,Nearer=1.5625f; // metres per packet, 1.25 squared
 unsigned groups=0,kept=0;
 size_t out=0;
 uint64_t switches=0,trimmed=0;
 void reset(){hidden_.clear();groups=kept=0;out=0;}
 bool select(Snapshot& s,std::vector<PosePart>& parts){
  auto& v=s.dynamics;
  const size_t total=v.size()/9;
  if(total<=Limit){switches+=hidden_.size();reset();return false;}
  std::erase_if(parts,[](const PosePart& p){return !p.count;});
  for(auto& p:parts)measure(v.data(),p);
  const auto n=unsigned(parts.size());
  parent_.resize(n);order_.resize(n);
  for(unsigned i=0;i<n;++i)parent_[i]=order_[i]=i;
  std::sort(order_.begin(),order_.end(),[&](unsigned a,unsigned b){return parts[a].lo[0]<parts[b].lo[0];});
  for(unsigned i=0;i<n;++i)for(unsigned j=i+1;j<n&&parts[order_[j]].lo[0]<=parts[order_[i]].hi[0]+.02f;++j)
   if(together(parts[order_[i]],parts[order_[j]]))parent_[root(order_[j])]=root(order_[i]);
  groups_.assign(n,{});
  for(unsigned i=0;i<n;++i){
   auto& g=groups_[root(i)];
   for(int k=0;k<3;++k){
    g.lo[k]=g.count?(std::min)(g.lo[k],parts[i].lo[k]):parts[i].lo[k];
    g.hi[k]=g.count?(std::max)(g.hi[k],parts[i].hi[k]):parts[i].hi[k];
   }
   g.count+=parts[i].count;
  }
  const auto distance=[&](const auto& box){
   float d=0;for(int k=0;k<3;++k){const float q=.5f*(box.lo[k]+box.hi[k])-s.camera[size_t(k)];d+=q*q;}return d;
  };
  order_.clear();
  for(unsigned i=0;i<n;++i)if(groups_[i].count){order_.push_back(i);groups_[i].rank=distance(groups_[i]);}
  // Every hidden Sim claims the nearest group of about its size. A much larger
  // one is an embrace with somebody who is shown, that is no reason to hide both.
  for(const auto& h:hidden_){
   Group* found=nullptr;float best=Step*Step;
   for(const auto i:order_){
    auto& g=groups_[i];float d=0;
    for(int k=0;k<3;++k)d+=(g.at(k)-h.at[k])*(g.at(k)-h.at[k]);
    if(d<best&&!g.hidden&&g.count*4<=h.count*5){best=d;found=&g;}
   }
   if(found){found->hidden=true;found->rank*=Nearer;}
  }
  std::sort(order_.begin(),order_.end(),[&](unsigned a,unsigned b){
   const auto &x=groups_[a],&y=groups_[b];
   if(x.rank!=y.rank)return x.rank<y.rank;
   return x.count!=y.count?x.count>y.count:x.at(0)<y.at(0);
  });
  size_t used=0;bool full=false;
  hidden_.clear();groups=unsigned(order_.size());kept=0;
  for(const auto i:order_){
   auto& g=groups_[i];
   g.kept=used+g.count<=(g.hidden?Limit:poseFaces)&&!(g.hidden&&full);
   switches+=g.kept==g.hidden;
   if(g.kept){used+=g.count;++kept;continue;}
   full=true;hidden_.push_back({{g.at(0),g.at(1),g.at(2)},g.count});
  }
  if(!used){ // one tangle larger than the whole budget, keep its nearest draws
   order_.resize(n);
   for(unsigned i=0;i<n;++i){parent_[i]=order_[i]=i;groups_[i].rank=distance(parts[i]);}
   std::sort(order_.begin(),order_.end(),[&](unsigned a,unsigned b){return groups_[a].rank<groups_[b].rank;});
   used=fill(parts);hidden_.clear();
  }
  out=total-used;
  if(!out)return false;
  ++trimmed;
  size_t to=0;
  for(unsigned i=0;i<n;++i){
   if(!groups_[root(i)].kept)continue;
   if(to!=parts[i].first)std::memmove(v.data()+to*9,v.data()+parts[i].first*9,parts[i].count*9*sizeof(float));
   to+=parts[i].count;
  }
  v.resize(to*9);
  return true;
 }
};
// Far beyond any budget (about thirty Sims in full detail) small parts are left
// out before they are captured. The rule depends on the size of a draw only, so
// it does not matter in which order the game's threads record.
class PoseFloor {
 std::vector<unsigned> sizes_;
public:
 unsigned size=0;
 template<class Rows,class Use>void update(const Rows& rows,Use use,uint64_t budget){
  uint64_t total=0,above=0;
  for(const auto& row:rows)if(use(row)){total+=row.n;if(row.n>=size)above+=row.n;}
  if(total<=budget/20*17){size=0;return;}
  if(!size&&total<=budget)return;
  if(size&&above<=budget&&above>=budget/20*13)return;
  sizes_.clear();
  for(const auto& row:rows)if(use(row))sizes_.push_back(row.n);
  std::sort(sizes_.begin(),sizes_.end(),std::greater<>{});
  uint64_t sum=0;unsigned last=0;size=~0u;
  for(size_t i=0;i<sizes_.size();){
   size_t j=i;uint64_t same=0;while(j<sizes_.size()&&sizes_[j]==sizes_[i])same+=sizes_[j++];
   if(sum+same>budget/20*19){if(!last)last=sizes_[i]+1;break;}
   sum+=same;last=sizes_[i];i=j;
  }
  size=last;
 }
};
} // namespace gather::detail
