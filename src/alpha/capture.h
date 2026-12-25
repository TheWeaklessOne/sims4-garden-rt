#pragma once
#include "mesh.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
namespace ts4alpha {
namespace detail {
struct Counters {
 std::atomic_uint bind{},format{},resource{},create{},owners{},copies{};
 std::atomic_uint context{},foreign{},proxy{},native{},busy{},mapErrors{},lastHR{};
 std::atomic_uint decode{},nonFinite{},mesh{},exceptions{},scale1{},scale2{},scale4{};
 std::atomic_uint solid{},empty{},cut{},lastW{},lastH{},lastLow{},lastHigh{},areaPPM{};
};
inline Counters counts;
// In ReShade, context->GetDevice may expose the wrapping device while
// texture->GetDevice returns the underlying device. Never accept a third one.
inline bool compatible(const void* owner,const void* recorded,const void* caller) noexcept {
 return owner&&recorded&&caller&&(owner==caller||recorded==caller);
}
inline double area(const float* xyz,size_t vertices) noexcept {
 double result=0;
 for(size_t t=0;t+2<vertices;t+=3){
  const float* p=xyz+t*3;
  const double a=p[3]-p[0],b=p[4]-p[1],c=p[5]-p[2];
  const double d=p[6]-p[0],e=p[7]-p[1],f=p[8]-p[2];
  const double x=b*f-c*e,y=c*d-a*f,z=a*e-b*d;
  result+=std::sqrt(x*x+y*y+z*z);
 }
 return result*.5;
}
}
class Capture {
 Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
 Microsoft::WRL::ComPtr<ID3D11Device> recorded;
 unsigned w{},h{};
 bool wrapU{},wrapV{};
 static bool address(D3D11_TEXTURE_ADDRESS_MODE m){
  return m==D3D11_TEXTURE_ADDRESS_WRAP||m==D3D11_TEXTURE_ADDRESS_CLAMP;
 }
public:
 // Process lifetime, separate from the per-snapshot counters in gather.
 static void report(FILE* file) noexcept {
  if(!file)return;
  const auto& c=detail::counts;
  std::fprintf(file,"alpha_total bind=%u format=%u resource=%u create=%u owners=%u copies=%u context=%u foreign=%u proxy=%u native=%u busy=%u map=%u last_hr=%08x decode=%u nonfinite=%u mesh=%u exceptions=%u\n",
    c.bind.load(),c.format.load(),c.resource.load(),c.create.load(),c.owners.load(),c.copies.load(),
    c.context.load(),c.foreign.load(),c.proxy.load(),c.native.load(),c.busy.load(),c.mapErrors.load(),
    c.lastHR.load(),c.decode.load(),c.nonFinite.load(),c.mesh.load(),c.exceptions.load());
  std::fprintf(file,"alpha_shape scale4=%u scale2=%u scale1=%u solid=%u empty=%u cut=%u last_wh=%ux%u last_alpha=%u..%u last_kept_ppm=%u\n",
    c.scale4.load(),c.scale2.load(),c.scale1.load(),c.solid.load(),c.empty.load(),c.cut.load(),
    c.lastW.load(),c.lastH.load(),c.lastLow.load(),c.lastHigh.load(),c.areaPPM.load());
 }
 // Record the actual texture BEFORE a later draw can overwrite/rebind it.
 // Only call for counterVS/counterPS with matching geometry in this command list.
 bool record(ID3D11DeviceContext* ctx) noexcept {
  using Microsoft::WRL::ComPtr;
  auto& stats=detail::counts;
  staging.Reset();recorded.Reset();
  if(!ctx){++stats.context;return false;}
  ComPtr<ID3D11ShaderResourceView> view;
  ComPtr<ID3D11SamplerState> sampler;
  ctx->PSGetShaderResources(2,1,&view);
  ctx->PSGetSamplers(1,1,&sampler);
  if(!view||!sampler){++stats.bind;return false;}
  D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
  D3D11_SAMPLER_DESC s{};
  view->GetDesc(&srv);
  sampler->GetDesc(&s);
  if(srv.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D||
     (srv.Format!=DXGI_FORMAT_BC3_UNORM&&srv.Format!=DXGI_FORMAT_BC3_UNORM_SRGB)||
     s.Filter!=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT||s.MinLOD>0.f||s.MaxLOD<0.f||
     s.MipLODBias!=0.f||!address(s.AddressU)||!address(s.AddressV)){++stats.format;return false;}
  ComPtr<ID3D11Resource> src;
  ComPtr<ID3D11Texture2D> tex;
  view->GetResource(&src);
  if(!src||FAILED(src.As(&tex))){++stats.resource;return false;}
  D3D11_TEXTURE2D_DESC d{};
  tex->GetDesc(&d);
  const UINT lod=srv.Texture2D.MostDetailedMip;
  if(lod>=d.MipLevels||d.ArraySize!=1||d.SampleDesc.Count!=1||
     (d.MiscFlags&D3D11_RESOURCE_MISC_RESOURCE_CLAMP)){++stats.resource;return false;}
  w=d.Width>>lod; h=d.Height>>lod;
  if(!w||!h||w%4||h%4||w>128||h>128){++stats.resource;return false;}
  wrapU=s.AddressU==D3D11_TEXTURE_ADDRESS_WRAP;
  wrapV=s.AddressV==D3D11_TEXTURE_ADDRESS_WRAP;
  D3D11_TEXTURE2D_DESC dst{};
  dst.Width=w; dst.Height=h; dst.MipLevels=dst.ArraySize=1; dst.Format=srv.Format;
  dst.SampleDesc.Count=1; dst.Usage=D3D11_USAGE_STAGING; dst.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
  ctx->GetDevice(&recorded);
  if(!recorded){++stats.context;return false;}
  HRESULT hr=recorded->CreateTexture2D(&dst,nullptr,&staging);
  if(FAILED(hr)){++stats.create;stats.lastHR=unsigned(hr);return false;}
  ComPtr<ID3D11Device> sourceOwner,stagingOwner;
  src->GetDevice(&sourceOwner);
  staging->GetDevice(&stagingOwner);
  if(!sourceOwner||sourceOwner.Get()!=stagingOwner.Get()){
   staging.Reset();recorded.Reset();++stats.owners;return false;
  }
  ctx->CopySubresourceRegion(staging.Get(),0,0,0,0,src.Get(),lod,nullptr);
  ++stats.copies;
  return true;
 }

 // The caller's batch event must cover the executed copy and stream output.
 // Readback can only happen on that device's immediate context, never wait.
 bool resolve(ID3D11DeviceContext* ctx,const float* xyz,const float* uvz,size_t vertices,
              size_t strideFloats,std::vector<float>& out,size_t budget=2048,
              RegionCache* cache=nullptr) const noexcept {
  auto& stats=detail::counts;
  if(!ctx||!staging||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE){++stats.context;return false;}
  Microsoft::WRL::ComPtr<ID3D11Device> src,dst;
  ctx->GetDevice(&dst);
  staging->GetDevice(&src);
  if(!detail::compatible(src.Get(),recorded.Get(),dst.Get())){++stats.foreign;return false;}
  if(src.Get()!=dst.Get())++stats.proxy;else ++stats.native;
  if(!xyz||!uvz||!vertices||vertices%3||vertices>12288||strideFloats<3||strideFloats>64){
   ++stats.mesh;return false;
  }
  for(size_t i=0;i<vertices;i++)for(size_t k=0;k<3;k++){
   if(!(std::abs(uvz[i*strideFloats+k])<65536)){
    ++stats.nonFinite;return false;
   }
  }
  try {
   Mask m{};
   m.wrapU=wrapU;m.wrapV=wrapV;
   {
    D3D11_MAPPED_SUBRESOURCE map{};
    HRESULT hr=ctx->Map(staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&map);
    if(FAILED(hr)){
     if(hr==DXGI_ERROR_WAS_STILL_DRAWING)++stats.busy;else ++stats.mapErrors;
     stats.lastHR=unsigned(hr);return false;
    }
    struct Guard {
     ID3D11DeviceContext* ctx;
     ID3D11Texture2D* tex;
     ~Guard(){ctx->Unmap(tex,0);}
    } guard{ctx,staging.Get()};
    if(!m.decode(w,h,map.pData,map.RowPitch)){++stats.decode;return false;}
   }
   stats.lastW=w;stats.lastH=h;
   const auto range=std::minmax_element(m.a.begin(),m.a.end());
   stats.lastLow=*range.first;stats.lastHigh=*range.second;
   const size_t base=out.size();
   const double before=detail::area(xyz,vertices);
   int scale=0;
    if(!bake(m,xyz,uvz,vertices,strideFloats,out,budget,&scale,cache)){++stats.mesh;return false;}
   if(scale==4)++stats.scale4;else if(scale==2)++stats.scale2;else ++stats.scale1;
   const double after=base==out.size()?0:detail::area(out.data()+base,(out.size()-base)/3);
   const double fraction=before>0?after/before:0;
   if(after==0)++stats.empty;else if(fraction<.9999)++stats.cut;else ++stats.solid;
   stats.areaPPM=unsigned((std::min)(fraction,2.)*1000000+.5);
   return true;
  }catch(...){++stats.exceptions;return false;}
 }
};
} // namespace ts4alpha
