#pragma once
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdint>
#include <generated/motion_baked.h>

// A moving Sim (negative high-depth alpha) is explicitly distinct from wind
// (positive alpha). Only remember luminance and depth, never copy an old color
// into the current frame. No previous full-resolution image or per-frame map.
namespace ts4reveal {
using Microsoft::WRL::ComPtr;
static constexpr const char cs[]=R"shader(
cbuffer State : register(b0) {
 float2 inSize; float2 outSize;
 float2 jitter; float direction; uint readHistory;
}
Texture2D<float4> pose:register(t0);
Texture2D<float> depth:register(t1);
Texture2D<float2> velocity:register(t2);
Texture2D<float4> raster:register(t3);
Texture2D<float4> reconstructed:register(t4);
RWTexture2D<uint> history:register(u0);
RWTexture2D<float4> result:register(u1);
float y(float3 rgb){return dot(rgb,float3(.2126,.7152,.0722));}
[numthreads(8,8,1)]
void main(uint2 q:SV_DispatchThreadID){
 if(any(q>=uint2(outSize)))return;
 float2 pixel=(float2(q)+.5)*inSize/outSize+jitter;
 int2 b=clamp(int2(pixel),0,int2(inSize)-1);
 float4 dst=reconstructed[q];
 float4 skin=pose[b];
 float z=depth[b];
 // Do not blend a background into an actor. A recent moving skin sample
 // *at this output coordinate* is only a reason to consider the background.
 bool actor=skin.w<=-1 && abs(((-skin.w-1)+skin.z)/2048.f-z)<6.01f/16777215.f;
 uint saved=readHistory ? history[q] : 0;
 uint age=saved&255u;
 if(actor) {
  float2 flow=skin.xy*outSize*.5;
  float speed=dot(flow,flow);
  if(speed>.0324f && speed<4096.f && all(isfinite(flow))) {
   uint l=(uint)round(saturate(y(raster[b].rgb))*255.f);
   saved=((uint)round(saturate(z)*65535.f)<<16)|(l<<8)|11u;
  } else saved=0;
 } else if(age>0) {
  float z0=float(saved>>16)/65535.f;
  float2 cameraMotion=velocity[b]*outSize/inSize;
  float separation=max(.0004f,abs(z0-(direction>0?1.f:0.f))*.11f);
  if((z-z0)*direction>separation && dot(cameraMotion,cameraMotion)<.09f &&
     all(b>=1) && all(b<int2(inSize)-1)) {
   float3 raw=raster[b].rgb;
   float luma=y(raw);
   float trail=y(dst.rgb)-luma;
   float delta=float((saved>>8)&255u)/255.f-luma;
   if(abs(delta)>.065 && trail*delta>0 && abs(trail)>.008) {
    // Require support on the current grid around the unjittered pixel. A
    // mixed or textured background is left alone. No sharpening on edges.
    float3 lo=raw,hi=raw;
    bool clear=true;
    [unroll]for(int j=-1;j<=1;++j)
    [unroll]for(int i=-1;i<=1;++i){
     int2 a=b+int2(i,j);
     float3 test=raster[a].rgb;
     clear=clear && (depth[a]-z0)*direction>separation;
     if(i==0 || j==0){lo=min(lo,test);hi=max(hi,test);}
    }
    float range=max(hi.r-lo.r,max(hi.g-lo.g,hi.b-lo.b));
    if(clear && range<.16f) {
     float3 goal=clamp(dst.rgb,lo-.005f,hi+.005f);
     float blend=.82f*smoothstep(.008,.045,abs(trail))*(1-smoothstep(.04,.16,range));
     blend*=smoothstep(.06,.16,abs(delta))*smoothstep(0,4,(float)age);
     dst.rgb+=clamp(goal-dst.rgb,-.125f,.125f)*blend;
    }
   }
   saved=age>1?saved-1:0;
  } else saved=0;
 }
 history[q]=saved;
 result[q]=dst;
}
)shader";
class Reveal {
 ComPtr<ID3D11ComputeShader> shader;
 ComPtr<ID3D11Buffer> constants;
 ComPtr<ID3D11ShaderResourceView> view;
 ComPtr<ID3D11UnorderedAccessView> out,history;
 unsigned w=0,h=0;
 uint64_t last=0,lastActor=0;
 HRESULT status=S_OK;
 bool ready(ID3D11Device* d,unsigned width,unsigned height){
  if(FAILED(status))return false;
  if(!shader){
   static_assert(garden_baked::sourceId(cs)==garden_baked::revealSource);
   if(FAILED(status=d->CreateComputeShader(garden_baked::reveal,sizeof(garden_baked::reveal),nullptr,&shader)))return false;
   D3D11_BUFFER_DESC b{};b.ByteWidth=32;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
   if(FAILED(status=d->CreateBuffer(&b,nullptr,&constants)))return false;
  }
  if(w==width&&h==height&&view&&out&&history)return true;
  view.Reset();history.Reset();out.Reset();last=0;
  D3D11_TEXTURE2D_DESC t{};
  t.Width=width;t.Height=height;t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
  t.Format=DXGI_FORMAT_R32_UINT;t.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
  ComPtr<ID3D11Texture2D> texture;
  if(FAILED(status=d->CreateTexture2D(&t,nullptr,&texture))||
     FAILED(status=d->CreateUnorderedAccessView(texture.Get(),nullptr,&history)))return false;
  t.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;t.BindFlags|=D3D11_BIND_SHADER_RESOURCE;
  if(FAILED(status=d->CreateTexture2D(&t,nullptr,texture.ReleaseAndGetAddressOf()))||
     FAILED(status=d->CreateUnorderedAccessView(texture.Get(),nullptr,&out))||
     FAILED(status=d->CreateShaderResourceView(texture.Get(),nullptr,&view)))return false;
  w=width;h=height;
  return true;
 }
public:
 uint64_t frames=0,skips=0,fails=0,empty=0;
 HRESULT code() const{return status;}
 ID3D11ShaderResourceView* apply(ID3D11DeviceContext* ctx,uint64_t frame,
    ID3D11ShaderResourceView* pose,ID3D11ShaderResourceView* depth,ID3D11ShaderResourceView* motion,
    ID3D11ShaderResourceView* raster,ID3D11ShaderResourceView* result,
    unsigned iw,unsigned ih,unsigned ow,unsigned oh,float jx,float jy,bool reversed,bool clear,bool actor) {
  // The wind field shares this texture but cannot create a Sim trail. Once
  // the last actor's 11-frame mark expires, avoid even allocating the pass.
  if(clear)lastActor=0;
  if(actor)lastActor=frame;
  if(!lastActor||frame<lastActor||frame-lastActor>11){++empty;last=0;return result;}
  if(!pose||!depth||!motion||!raster||!result){++skips;last=0;return result;}
  ComPtr<ID3D11Device> d;ctx->GetDevice(&d);
  if(!ready(d.Get(),ow,oh)){++fails;last=0;return result;}
  struct Params {float iw,ih,ow,oh,jx,jy,sign;unsigned read;};
  static_assert(sizeof(Params)==32);
  Params q{float(iw),float(ih),float(ow),float(oh),jx,jy,reversed?-1.f:1.f,UINT(!clear&&last&&last+1==frame)};
  ctx->ClearState();
  ctx->UpdateSubresource(constants.Get(),0,nullptr,&q,0,0);
  ID3D11ShaderResourceView* inputs[]={pose,depth,motion,raster,result};
  ID3D11UnorderedAccessView* outputs[]={history.Get(),out.Get()};
  ctx->CSSetShader(shader.Get(),nullptr,0);
  ctx->CSSetConstantBuffers(0,1,constants.GetAddressOf());
  ctx->CSSetShaderResources(0,5,inputs);
  ctx->CSSetUnorderedAccessViews(0,2,outputs,nullptr);
  ctx->Dispatch((ow+7)/8,(oh+7)/8,1);
  ctx->ClearState();
  last=frame;++frames;return view.Get();
 }
};
}
