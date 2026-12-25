#pragma once
#include "surface_ids.h"
#include "surface_patch.h"
#include "water.h"

struct TS4Material {
 using PS=Microsoft::WRL::ComPtr<ID3D11PixelShader>;
 struct Entry { std::vector<unsigned char> code;PS replacement; unsigned hash=0; bool failed=false; };
 using Item=std::shared_ptr<Entry>; // code and hash never change after registration
 std::map<uint64_t,Item> pool;
 // Shared by recorders, shader creation and pipeline destruction, which can
 // arrive with a driver lock held. Never call D3D or drop a shader under it.
 std::mutex guard;
 std::atomic<unsigned> water{},grass{},land{},errors{};
 static inline std::atomic<unsigned> raised{},requested{};
 static bool sampler(reshade::api::device *d,reshade::api::sampler_desc &s){
  if(d->get_api()!=reshade::api::device_api::d3d11 ||
     s.filter!=reshade::api::filter_mode::anisotropic || s.max_anisotropy!=4.f)return false;
  s.max_anisotropy=16.f;
  ++requested;
  return true;
 }
 static void sampled(reshade::api::device*,const reshade::api::sampler_desc& s,reshade::api::sampler){
  if(s.filter==reshade::api::filter_mode::anisotropic && s.max_anisotropy==16.f)++raised;
 }
 void init(uint64_t id,unsigned hash,const void *bytes,size_t size){
  std::vector<unsigned char> data;
  if(!TS4Water::build(hash,bytes,size,data)&&!TS4SurfacePatch::build(hash,bytes,size,data))return;
  auto item=std::make_shared<Entry>();
  item->code=std::move(data);item->hash=hash;
  std::lock_guard lock(guard);
  pool[id].swap(item); // a stale owner of a reused id is released after the lock
 }
 void erase(uint64_t id){
  decltype(pool)::node_type old;
  std::lock_guard lock(guard);
  old=pool.extract(id);
 }
 void clear(){
  decltype(pool) old;
  std::lock_guard lock(guard);
  pool.swap(old);
 }
 bool apply(ID3D11DeviceContext* ctx,uint64_t vsId,unsigned vs,unsigned ps,unsigned n,unsigned inst,
            unsigned first,int base,unsigned firstInst){
  const bool lake=vs==0xb5d25a39 && ps==0xb34948f3;
  const auto group=lake?0:TS4SurfaceIds::kind(vs,ps);
  if(!lake && group!=2 && group!=3)return false;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex;
  ctx->VSGetShader(&vertex,nullptr,nullptr);
  if(!vertex||(uint64_t)vertex.Get()!=vsId)return false;
  PS actual;
  UINT classes=0;
  ctx->PSGetShader(&actual,nullptr,&classes);
  if(!actual||classes||!inst||!n)return false;
  PS shader;
  Item item;
  {
   std::lock_guard lock(guard);
   auto it=pool.find((uint64_t)actual.Get());
   if(it==pool.end()||it->second->failed||it->second->hash!=ps)return false;
   item=it->second;shader=item->replacement;
  }
  if(!shader){
   // The bound original pins its id, two recorders may at worst build twice.
   Microsoft::WRL::ComPtr<ID3D11Device> d;ctx->GetDevice(&d);
   PS fresh;
   const bool built=d&&SUCCEEDED(d->CreatePixelShader(item->code.data(),item->code.size(),nullptr,&fresh));
   std::lock_guard lock(guard);
   if(!built){item->failed=true;++errors;return false;}
   if(!item->replacement)item->replacement=fresh;
   shader=item->replacement;
  }
  ctx->PSSetShader(shader.Get(),nullptr,0);
  if(inst==1&&!firstInst)ctx->DrawIndexed(n,first,base);
  else ctx->DrawIndexedInstanced(n,inst,first,base,firstInst);
  ctx->PSSetShader(actual.Get(),nullptr,0);
  ++(lake?water:group==2?grass:land);
  return true;
 }
 void report(FILE*f){
  fprintf(f,"garden af4to16=%u af16=%u water=%u grass=%u land=%u errors=%u\n",
    requested.load(),raised.load(),water.load(),grass.load(),land.load(),errors.load());
 }
};
