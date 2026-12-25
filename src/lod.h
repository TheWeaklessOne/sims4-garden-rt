#pragma once
#include <bit>

// Only diffuse slots identified in the game's material bytecode participate.
// A lower LOD on interface, shadow or normal textures would be a different change.
namespace gardenrt {
struct DetailSamplers {
 using S=ID3D11SamplerState;
 struct Entry { ComPtr<S> input, biased; int eighth; };
 // Present takes the same mutex for its report. No D3D call and no final
 // Release while it is held.
 std::mutex guard;
 std::vector<Entry> cache;
 std::atomic<float> offset{};
 std::atomic<unsigned long long> draws{},changed{},errors{};
 void clear(){
  std::vector<Entry> old;
  std::lock_guard l(guard);cache.swap(old);draws=changed=errors=0;
 }
 ComPtr<S> get(S* s,int eighth){
  if(!s||eighth>=0)return {};
  {
   std::lock_guard l(guard);
   for(auto& e:cache)if(e.input.Get()==s&&e.eighth==eighth)return e.biased;
   if(cache.size()>=256)return {};
  }
  Entry fresh{s,{},eighth}; // unsuitable samplers are remembered as empty
  D3D11_SAMPLER_DESC d;s->GetDesc(&d);
  if(d.Filter==D3D11_FILTER_ANISOTROPIC&&d.MaxAnisotropy>=4&&d.MaxLOD>1&&std::abs(d.MipLODBias)<=.02f){
   d.MipLODBias+=(float)eighth/8.f;
   ComPtr<ID3D11Device> owner;s->GetDevice(&owner);
   if(FAILED(owner->CreateSamplerState(&d,&fresh.biased)))++errors;
  }
  std::lock_guard l(guard);
  for(auto& e:cache)if(e.input.Get()==s&&e.eighth==eighth)return e.biased;
  if(cache.size()<256)cache.push_back(fresh);
  return fresh.biased;
 }
 void report(FILE* fp){
  size_t entries;
  {std::lock_guard l(guard);entries=cache.size();}
  fprintf(fp,"detail bias=%.3f cache=%zu draws=%llu slots=%llu errors=%llu\n",offset.load(),entries,draws.load(),changed.load(),errors.load());
 }
 struct Scoped {
  ID3D11DeviceContext* ctx;
  S* saved[16];unsigned first{},count{};
  Scoped(DetailSamplers& pool,ID3D11DeviceContext* c,UINT vs,UINT ps,bool active):ctx(c){
   if(!active)return;
   const float bias=pool.offset.load(std::memory_order_relaxed);
   if(bias>-.06f)return;
   auto slots=TS4SurfaceIds::slots(vs,ps);
   if(!slots)return;
   const auto group=TS4SurfaceIds::kind(vs,ps);
   const int eighth=(int)std::lround(8.f*bias*(group<=2?.60f:1.f));
   if(!eighth)return;
   first=std::countr_zero(slots);count=std::bit_width(slots)-first;
   c->PSGetSamplers(first,count,saved);
   unsigned n=0;
   S* replacement[16];ComPtr<S> refs[16];
   for(unsigned k=0;k<count;++k){
    replacement[k]=saved[k];
    if(slots&(1u<<(first+k))){
     refs[k]=pool.get(saved[k],eighth);
     if(refs[k]){replacement[k]=refs[k].Get();++n;}
    }
   }
   if(!n){cleanup();return;}
   ++pool.draws;pool.changed+=n;
   c->PSSetSamplers(first,count,replacement);
  }
  void cleanup(){while(count)if(auto p=saved[--count])p->Release();}
  ~Scoped(){if(count){ctx->PSSetSamplers(first,count,saved);cleanup();}}
  Scoped(const Scoped&)=delete;
  Scoped& operator=(const Scoped&)=delete;
 };
};
static DetailSamplers lod;
}
