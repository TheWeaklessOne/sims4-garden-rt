#pragma once
#include "scene.h"
#include "programs.h"
#include <atomic>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <array>
#include <bit>
#include <map>
#include <utility>
#include "../radiance/radiance.h"

namespace gather::detail {
using Microsoft::WRL::ComPtr;
struct MaterialTarget {
 ComPtr<ID3D11Texture2D> texture;
 ComPtr<ID3D11RenderTargetView> view;
 UINT height{};
 uint64_t ticket{};
 bool repeated=false;
 std::atomic<bool> broken{false}; // reserved, but never drawn
};
struct MaterialSlice {
 std::shared_ptr<MaterialTarget> target;
 unsigned rows{},first{};
};
struct MaterialPage {
 ComPtr<ID3D11Texture2D> texture;
 UINT height{};
};
struct MaterialRead {
 ID3D11DeviceContext* ctx{};
 ID3D11Texture2D* tex{};
 D3D11_MAPPED_SUBRESOURCE map{};
 ~MaterialRead(){if(tex)ctx->Unmap(tex,0);}
 HRESULT open(ID3D11DeviceContext* c,ID3D11Texture2D* t){
  auto hr=c->Map(t,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&map);
  if(hr==S_OK){ctx=c;tex=t;}
  return hr;
 }
};
struct MaterialDiagnostics {
 uint64_t created{},reused{},unavailable{},shaderFail{},stateMiss{},allocFail{},overlap{},copied{},failedMap{};
 uint64_t floorKnown{},wallKnown{},invalid{},readBytes{};
 HRESULT last=S_OK;
};

static_assert(ts4rad::samples==3&&ts4rad::format==DXGI_FORMAT_R16G16B16A16_FLOAT);
// Preserve only pipeline state touched by the probe. The SO replay has
// already rejected active GS/HS/DS and any non-empty stream-output binding.
struct MaterialBindings {
 ID3D11DeviceContext* ctx{};
 ComPtr<ID3D11DeviceContext1> modern;
 ComPtr<ID3D11RasterizerState> raster;
 ComPtr<ID3D11DepthStencilState> depth;
 ComPtr<ID3D11BlendState> blend;
 ComPtr<ID3D11DepthStencilView> dsv;
 ComPtr<ID3D11ShaderResourceView> ao;
 ComPtr<ID3D11SamplerState> aoSampler;
 UINT samplerSlot{};
 // The seven original PS variants use their AO sampler exclusively.
 // Keep ordinary filtering untouched. A black border would darken the
 // substitute 1x1 white map near its entire boundary.
 void clampBorder(UINT ps,ID3D11SamplerState* replacement){
  samplerSlot=ts4rad::aoSampler(ps);
  if(samplerSlot>=D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT)return;
  ComPtr<ID3D11SamplerState> current;
  ctx->PSGetSamplers(samplerSlot,1,&current);
  if(!current)return;
  D3D11_SAMPLER_DESC d{};current->GetDesc(&d);
  if(d.AddressU!=D3D11_TEXTURE_ADDRESS_BORDER&&d.AddressV!=D3D11_TEXTURE_ADDRESS_BORDER)return;
  aoSampler=std::move(current);
  ctx->PSSetSamplers(samplerSlot,1,&replacement);
 }
 ComPtr<ID3D11Buffer> cb;
 UINT aoSlot{},first{},count{},mask{},ref{},numRT{},views=D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
 FLOAT factors[4]{};
 D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
 ID3D11RenderTargetView* outputs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
 bool save(ID3D11DeviceContext* c,UINT slot,UINT uavSlots){
  ComPtr<ID3D11PixelShader> shader;
  c->PSGetShader(&shader,nullptr,nullptr);
  if(!shader||slot>=D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT)return false;
  ComPtr<ID3D11Predicate> predicate;
  BOOL predicated=FALSE;c->GetPredication(&predicate,&predicated);
  if(predicate)return false;
  // Never run the original PS a second time with writable UAVs.
  ID3D11UnorderedAccessView* uavs[D3D11_1_UAV_SLOT_COUNT]{};
  c->OMGetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,0,uavSlots,uavs);
  bool busy=false;
  for(unsigned i=0;i<uavSlots;++i)if(uavs[i]){uavs[i]->Release();busy=true;}
  if(busy)return false;
  c->OMGetRenderTargets(UINT(std::size(outputs)),outputs,&dsv);
  for(unsigned i=0;i<std::size(outputs);i++)if(outputs[i])numRT=i+1;
  c->OMGetDepthStencilState(&depth,&ref);
  c->OMGetBlendState(&blend,factors,&mask);
  c->RSGetState(&raster);
  c->RSGetViewports(&views,viewports);
  aoSlot=slot;
  c->PSGetShaderResources(slot,1,&ao);
  if(SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&modern))))
   modern->GSGetConstantBuffers1(ts4rad::cbSlot,1,&cb,&first,&count);
  else c->GSGetConstantBuffers(ts4rad::cbSlot,1,&cb);
  ctx=c;
  return true;
 }
 ~MaterialBindings(){
  if(!ctx)return;
  ctx->GSSetShader(nullptr,nullptr,0);
  if(cb&&modern&&(first||count<4096))modern->GSSetConstantBuffers1(ts4rad::cbSlot,1,cb.GetAddressOf(),&first,&count);
  else ctx->GSSetConstantBuffers(ts4rad::cbSlot,1,cb.GetAddressOf());
  ctx->RSSetState(raster.Get());
  ctx->RSSetViewports(views,views?viewports:nullptr);
  ctx->OMSetRenderTargets(numRT,numRT?outputs:nullptr,dsv.Get());
  ctx->OMSetDepthStencilState(depth.Get(),ref);
  ctx->OMSetBlendState(blend.Get(),factors,mask);
  ctx->PSSetShaderResources(aoSlot,1,ao.GetAddressOf());
  if(aoSampler)ctx->PSSetSamplers(samplerSlot,1,aoSampler.GetAddressOf());
  for(auto* rtv:outputs)if(rtv)rtv->Release();
 }
};

// One small FP16 target per outstanding draw. The shader uses a constant
// viewport while the physical target is cropped to the minimum full rows.
// Sharing one writable atlas across deferred lists would let a replay clobber
// unrelated draws. A single packed staging page is private to the batch.
class MaterialPool {
public:
 using Targets=std::vector<std::shared_ptr<MaterialTarget>>;
 void take(Targets& out){pool.swap(out);usedRows=0;}
private:
 static constexpr UINT maxRows=2048; // 4 MiB packed, plus <=4 MiB of pooled targets
 std::vector<std::shared_ptr<MaterialTarget>> pool;
 UINT usedRows=0;
 std::atomic<uint64_t> shaderFail{0},stateMiss{0},allocFail{0};
 // Immutable, shared by every recorder and created without a lock.
 struct States {
  ComPtr<ID3D11GeometryShader> gs;
  ComPtr<ID3D11ShaderResourceView> white;
  ComPtr<ID3D11SamplerState> point;
  ComPtr<ID3D11Buffer> location;
  ComPtr<ID3D11RasterizerState> solid;
  ComPtr<ID3D11DepthStencilState> disabled;
  bool prepare(ID3D11Device* d,Programs& programs){
   point=programs.get<ID3D11SamplerState>(d,Programs::ColorState,0,[&](ID3D11SamplerState** out){
    D3D11_SAMPLER_DESC state{};
    state.Filter=D3D11_FILTER_MIN_MAG_MIP_POINT;
    state.AddressU=state.AddressV=state.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
    state.MaxAnisotropy=1;state.ComparisonFunc=D3D11_COMPARISON_NEVER;state.MaxLOD=FLT_MAX;
    return SUCCEEDED(d->CreateSamplerState(&state,out));});
   if(!point)return false;
   white=programs.get<ID3D11ShaderResourceView>(d,Programs::ColorState,1,[&](ID3D11ShaderResourceView** out){
    D3D11_TEXTURE2D_DESC t{};
    t.Width=t.Height=t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
    t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;t.Usage=D3D11_USAGE_IMMUTABLE;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    const uint32_t v=0xffffffff;
    D3D11_SUBRESOURCE_DATA init{&v,4,4};
    ComPtr<ID3D11Texture2D> tex;
    return SUCCEEDED(d->CreateTexture2D(&t,&init,&tex))&&SUCCEEDED(d->CreateShaderResourceView(tex.Get(),nullptr,out));});
   location=programs.get<ID3D11Buffer>(d,Programs::ColorState,2,[&](ID3D11Buffer** out){
    D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(ts4rad::Placement);
    b.Usage=D3D11_USAGE_IMMUTABLE;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    ts4rad::Placement at{};
    D3D11_SUBRESOURCE_DATA init{&at,0,0};
    return SUCCEEDED(d->CreateBuffer(&b,&init,out));});
   solid=programs.get<ID3D11RasterizerState>(d,Programs::ColorState,3,[&](ID3D11RasterizerState** out){
    D3D11_RASTERIZER_DESC rs{};
    rs.FillMode=D3D11_FILL_SOLID;rs.CullMode=D3D11_CULL_NONE;rs.DepthClipEnable=TRUE;
    return SUCCEEDED(d->CreateRasterizerState(&rs,out));});
   disabled=programs.get<ID3D11DepthStencilState>(d,Programs::ColorState,4,[&](ID3D11DepthStencilState** out){
    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;ds.DepthFunc=D3D11_COMPARISON_ALWAYS;
    return SUCCEEDED(d->CreateDepthStencilState(&ds,out));});
   return white&&location&&solid&&disabled;
  }
 };
 // Evicted textures go to the caller, which releases them without a lock.
 using Evicted=std::vector<std::shared_ptr<void>>;
 std::shared_ptr<MaterialTarget> acquire(UINT rows,MaterialDiagnostics& diag,Evicted* evicted){
  std::shared_ptr<MaterialTarget>* best=nullptr;
  for(auto& slot:pool)if(slot.use_count()==1&&slot->height>=rows&&(!best||slot->height<(*best)->height))best=&slot;
  if(best){++diag.reused;return *best;}
  if(usedRows+rows>maxRows){
   std::erase_if(pool,[&](auto& slot){
    if(slot.use_count()!=1)return false;
    if(evicted)evicted->push_back(slot);
    usedRows-=slot->height;return true;
   });
   if(usedRows+rows>maxRows)return {};
  }
  auto slot=std::make_shared<MaterialTarget>();
  slot->height=rows;usedRows+=rows;pool.push_back(slot);++diag.created;
  return slot;
 }
public:
 // Under the renderer lock. No D3D call.
 template<class D> void reserve(const D& draw,MaterialSlice& capture,MaterialDiagnostics& diag,Evicted* evicted=nullptr){
  if(draw.instances!=1||!draw.n||draw.n%3||draw.n/3>ts4rad::width*ts4rad::height/ts4rad::samples||
     !ts4rad::accepts(draw.vs,draw.ps)){++diag.unavailable;return;}
  const UINT n=(draw.n/3*ts4rad::samples+ts4rad::width-1)/ts4rad::width;
  auto slot=acquire(n,diag,evicted);
  if(!slot){++diag.allocFail;return;}
  slot->broken=false;
  capture.target=std::move(slot);capture.rows=n;
 }
 // Without the lock. A target which was not drawn is marked and never read.
 template<class D> void record(ID3D11DeviceContext* ctx,ID3D11Device* d,Programs& programs,const D& draw,const MaterialSlice& capture){
  const auto& slot=capture.target;
  if(!slot)return;
  slot->broken=true;
  States states;
  states.gs=programs.get<ID3D11GeometryShader>(d,Programs::Color,(uint64_t(draw.vs)<<32)|draw.ps,
     [&](ID3D11GeometryShader** out){return SUCCEEDED(ts4rad::create(d,draw.vs,draw.ps,out));});
  if(!states.gs){++shaderFail;return;}
  if(!states.prepare(d,programs)){++allocFail;return;}
  if(!slot->view){
   D3D11_TEXTURE2D_DESC t{};
   t.Width=ts4rad::width;t.Height=slot->height;
   t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;t.Format=ts4rad::format;t.BindFlags=D3D11_BIND_RENDER_TARGET;
   slot->texture.Reset();
   if(FAILED(d->CreateTexture2D(&t,nullptr,&slot->texture))||
      FAILED(d->CreateRenderTargetView(slot->texture.Get(),nullptr,&slot->view))){++allocFail;return;}
  }
  MaterialBindings save;
  const auto uavs=d->GetFeatureLevel()>=D3D_FEATURE_LEVEL_11_1?D3D11_1_UAV_SLOT_COUNT:D3D11_PS_CS_UAV_REGISTER_COUNT;
  if(!save.save(ctx,ts4rad::aoSlot(draw.ps),uavs)){++stateMiss;return;}
  const D3D11_VIEWPORT vp{0,0,float(ts4rad::width),float(ts4rad::height),0,1};
  const FLOAT missing[4]={-1,-1,-1,-1};
  ctx->ClearRenderTargetView(slot->view.Get(),missing);
  ctx->OMSetRenderTargets(1,slot->view.GetAddressOf(),nullptr);
  ctx->OMSetDepthStencilState(states.disabled.Get(),0);
  ctx->OMSetBlendState(nullptr,nullptr,~UINT(0));
  ctx->RSSetState(states.solid.Get());ctx->RSSetViewports(1,&vp);
  ctx->GSSetConstantBuffers(ts4rad::cbSlot,1,states.location.GetAddressOf());
  ctx->GSSetShader(states.gs.Get(),nullptr,0);
  ctx->PSSetShaderResources(save.aoSlot,1,states.white.GetAddressOf());
  save.clampBorder(draw.ps,states.point.Get());
  if(draw.indexed){
   if(draw.start)ctx->DrawIndexedInstanced(draw.n,1,draw.first,draw.base,draw.start);
   else ctx->DrawIndexed(draw.n,draw.first,draw.base);
  } else if(draw.start)ctx->DrawInstanced(draw.n,1,draw.first,draw.start);
  else ctx->Draw(draw.n,draw.first);
  slot->broken=false;
 }
 template<class Rows> void copy(ID3D11DeviceContext* ctx,ID3D11Device* d,Rows& rows,MaterialPage& page,
              ComPtr<ID3D11Texture2D>& out,uint64_t ticket,Stats& stats,MaterialDiagnostics& diag){
  diag.shaderFail+=shaderFail.exchange(0);diag.stateMiss+=stateMiss.exchange(0);diag.allocFail+=allocFail.exchange(0);
  UINT height=0;
  for(auto& row:rows){
   if(row.kind!=Kind::Floor&&row.kind!=Kind::Wall)continue;
   auto& sl=row.material;
   if(sl.target&&sl.target->broken)sl.target.reset();
   if(!sl.target){++stats.rgbMiss;continue;}
   if(sl.target->ticket==ticket){sl.target->repeated=true;++diag.overlap;continue;}
   sl.target->ticket=ticket;sl.target->repeated=false;
   sl.first=height;height+=sl.rows;++stats.rgbRecorded;
  }
  if(!height||height>maxRows)return;
  if(height>page.height){
   D3D11_TEXTURE2D_DESC t{};
   t.Width=ts4rad::width;t.Height=(std::min)(maxRows,UINT((height+15)&~15u));
   t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;t.Format=ts4rad::format;
   t.Usage=D3D11_USAGE_STAGING;t.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
   ComPtr<ID3D11Texture2D> staging;
   if(FAILED(diag.last=d->CreateTexture2D(&t,nullptr,&staging))){++diag.allocFail;return;}
   page.texture=staging;page.height=t.Height;
  }
  out=page.texture;
  for(const auto& row:rows){
   const auto& sl=row.material;
   if(!sl.target||sl.target->repeated)continue;
   const D3D11_BOX src{0,0,0,ts4rad::width,sl.rows,1};
   ctx->CopySubresourceRegion(out.Get(),0,0,sl.first,0,sl.target->texture.Get(),0,&src);
   stats.rgbBytes+=sl.rows*ts4rad::width*8;++diag.copied;
  }
  diag.readBytes+=stats.rgbBytes;
 }
};
inline float materialHalf(uint16_t h){
 const unsigned e=h>>10&31,m=h&1023;
 if(e==31)return NAN;
 if(!e)return (h&0x8000?-1.f:1.f)*float(m)*(1.f/16777216.f);
 return std::bit_cast<float>((unsigned(h&0x8000)<<16)|((e+112u)<<23)|(m<<13));
}
// Choose the closest pair if the third point is a strong outlier.
// Original PS alpha carries luminance, not opacity. A zero value is legal.
inline uint32_t materialSample(const D3D11_MAPPED_SUBRESOURCE& map,UINT first,UINT tri){
 unsigned c[3][3]{},n=0;
 for(unsigned i=0;i<3;i++){
  const unsigned p=3*tri+i;
  const auto* line=static_cast<const unsigned char*>(map.pData)+size_t(first+p/ts4rad::width)*map.RowPitch;
  const auto* raw=reinterpret_cast<const uint16_t*>(line)+4*(p%ts4rad::width);
  const float a=materialHalf(raw[3]);
  if(!(a>=0&&a<=8))continue;
  bool valid=true;
  for(unsigned j=0;j<3;j++){
   const auto value=materialHalf(raw[j]);
   if(!(value>=-.05f&&value<=16.f)){valid=false;break;}
   c[n][j]=unsigned(std::clamp(value,0.f,1.f)*255.f+.5f);
  }
  if(valid)++n;
 }
 if(n<2)return 0;
 auto diff=[&](unsigned a,unsigned b){
  int delta=0;
  for(unsigned j=0;j<3;j++)delta+=std::abs(int(c[a][j])-int(c[b][j]));
  return delta;
 };
 unsigned take=3; // bit mask, first two
 if(n==3){
  const int d[]={diff(0,1),diff(0,2),diff(1,2)};
  const auto [low,high]=std::minmax_element(d,d+3);
  const unsigned pair[]={3,5,6};
  take=*high>2*(*low)+72?pair[low-d]:7;
 }else if(diff(0,1)>255)return 0;
 uint32_t rgb=0;
 const unsigned count=take==7?3:2;
 for(unsigned j=0;j<3;j++){
  unsigned value=0;
  for(unsigned i=0;i<n;++i)if(take&(1u<<i))value+=c[i][j];
  rgb|=((value+1)/count)<<(j*8);
 }
 return rgb?rgb:1;
}
inline void appendMaterial(Snapshot& s,Kind kind,const MaterialSlice& slot,const MaterialRead& source,
                           UINT count,uint64_t ticket,MaterialDiagnostics& diag){
 auto& dst=kind==Kind::Floor?s.floorRGB:s.wallRGB;
 const size_t base=dst.size();dst.resize(base+count);
 if(!source.tex||!slot.target||slot.target->ticket!=ticket||slot.target->repeated||
     slot.rows*ts4rad::width<count*3||source.map.RowPitch<ts4rad::width*8){
  ++s.stats.rgbRejected;return;
 }
 unsigned valid=0;
 for(unsigned i=0;i<count;++i){
  auto rgb=materialSample(source.map,slot.first,i);
  dst[base+i]=rgb;valid+=unsigned(rgb!=0);
 }
 ++s.stats.rgbRead;
 s.stats.rgbInvalid+=count-valid;diag.invalid+=count-valid;
 if(kind==Kind::Floor){s.stats.rgbFloor+=valid;diag.floorKnown+=valid;}
 else {s.stats.rgbWall+=valid;diag.wallKnown+=valid;}
}
} // namespace gather::detail
