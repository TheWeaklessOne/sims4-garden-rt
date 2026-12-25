#pragma once
#include "scene.h"
#include <d3d11_1.h>
#include <wrl/client.h>
#include "../glass/masked.h"
#include "../emission/masked.h"
#include "../alpha/foliage.h"
#include "leaf1_bytecode.h"
#include "leaf2_bytecode.h"
#include "leaf3_bytecode.h"
#include "leaf4_bytecode.h"
#include "leaf5_bytecode.h"
#include "leaf6_bytecode.h"
#include "leaf_extra.h"
namespace gather::detail {
using Microsoft::WRL::ComPtr;
// In the 14 archived views the largest pre-opacity GS outputs plus a
// one-unit camera guard are 4460 for AnimatedTree, 3239 for instanced
// foliage and 2074 for the additional LODs. Both Mirror camera buffers
// together reserve 176552 before rejecting reflected draws.
inline constexpr unsigned leafMaxVertices=3*184320;
inline constexpr unsigned leafMaxOutput=56000+8192;
inline constexpr unsigned leafVariantCount=32;
// Slot 31 is not a shader of this file. ts4cutout has one per layout.
inline constexpr unsigned leafGeneric=31,leafGenericVertices=3*16384,leafGenericFirst=3*4096;
inline constexpr unsigned holedMaxOutput=24576;
inline constexpr unsigned maskedMaxVertices=3*16384;
inline constexpr unsigned maskedMaxOutput=24576;
inline constexpr unsigned leafCapacity(unsigned ps,unsigned variant) {
 if(!variant)return leafGenericVertices;
 if(variant==1||variant==22)return 3u*4608;
 if(variant==2||variant==26)return 3u*4096;
 if(variant==12||variant==15||variant==24)return 3u*2304;
 if(variant==13||variant==14||variant==21||variant==23||ps==0xea47c780)return 3u*2048;
 return 3u*6144;
}
inline unsigned leafVariant(unsigned ps){
 switch(ps) {
  case 0x765c87f4:return 1; // AnimatedTree, long UV
  case 0x1044f504:case 0x5d062176:case 0x47f54110:return 1; // AnimatedTree, seasonal material
  case 0xbb5f229b:case 0x2ac6ad60:return 2; // long instanced mesh
  case 0x400b1740:case 0x5d9d1c6a:return 3; // short grass
  case 0xa705fbf9:case 0xea47c780:return 4; // short instanced mesh
  case 0xa89feb2d:return 5; // long grass
  case 0x16f930ee:case 0x354d6868:case 0x6efe6a55:return 6;
  // Phong cutouts, TEXCOORD2. Additional packed TEXCOORD4 in the
  // DirtOverlay signatures, COLOR1 for variants without TEXCOORD5.
  case 0x34df9244:case 0xf646b331:case 0x50c6ee30:return 7;
  case 0xb22e09b6:case 0xee5f7afe:case 0x036a74c6:case 0x5414fb47:return 8;
  case 0x66e6c969:case 0xe9b9a1b8:case 0x7dc6ffa5:case 0xbee32d74:return 9;
  case 0x58d1c204:case 0x9ccd2fef:case 0xf7ed481e:case 0x57e5a296:return 10;
  case 0x3cd180b3:case 0x276047e3:case 0xa83a2b22:case 0xe45281b2:return 11;
  case 0x9bfc8545:case 0x2515b414:return 12; // SimpleTree
  case 0x4a43fc7d:return 13; // SimpleTree with TEXCOORD6
  case 0xb12a781e:return 14; // AnimatedTree, no TEXCOORD6
  case 0xcc543607:return 15; // instanced diffuse t3/s2
  case 0xcd229c8a:return 20; // instanced scrolling light
  case 0x45eecc23:return 21; // snowy tree, fixed threshold
  case 0xb4bfc811:return 22;
  case 0x916f889e:return 23; // snow, diffuse t3/s2
  case 0x83a6d12a:return 24; // snow, diffuse t4/s3
  case 0xbc4dbefa:return 25; // snow-adjusted instanced opacity
  case 0x7b376733:return 26;
  case 0x467bc591:case 0x57018552:return 27; // snow-adjusted grass
  case 0xf149a11e:return 28;
  case 0x1ec08261:return 29;
  case 0x53d266d1:return 30;
  default:return ts4glass::variant(ps);
 }
}
inline bool createLeaf(ID3D11Device* dev,unsigned kind,ID3D11GeometryShader** gs){
 const struct {const unsigned char* data; size_t length;} blobs[]={
  {nullptr,0},{leaf1Bytecode,sizeof(leaf1Bytecode)},{leaf2Bytecode,sizeof(leaf2Bytecode)},
  {leaf3Bytecode,sizeof(leaf3Bytecode)},{leaf4Bytecode,sizeof(leaf4Bytecode)},{leaf5Bytecode,sizeof(leaf5Bytecode)},
  {leaf6Bytecode,sizeof(leaf6Bytecode)},{leaf7Bytecode,sizeof(leaf7Bytecode)},
  {leaf8Bytecode,sizeof(leaf8Bytecode)},{leaf9Bytecode,sizeof(leaf9Bytecode)},
  {leaf10Bytecode,sizeof(leaf10Bytecode)},{leaf11Bytecode,sizeof(leaf11Bytecode)},
  {leaf12Bytecode,sizeof(leaf12Bytecode)},{leaf13Bytecode,sizeof(leaf13Bytecode)},
  {leaf14Bytecode,sizeof(leaf14Bytecode)},{leaf15Bytecode,sizeof(leaf15Bytecode)},
  {},{},{},{},{}, // 16..20 belong to glass and emissive masks
  {leaf21Bytecode,sizeof(leaf21Bytecode)},{leaf22Bytecode,sizeof(leaf22Bytecode)},
  {leaf23Bytecode,sizeof(leaf23Bytecode)},{leaf24Bytecode,sizeof(leaf24Bytecode)},
  {leaf25Bytecode,sizeof(leaf25Bytecode)},{leaf26Bytecode,sizeof(leaf26Bytecode)},
  {leaf27Bytecode,sizeof(leaf27Bytecode)},{leaf28Bytecode,sizeof(leaf28Bytecode)},
  {leaf29Bytecode,sizeof(leaf29Bytecode)},{leaf30Bytecode,sizeof(leaf30Bytecode)}
 };
 if(!dev||!gs||!kind||kind>=leafVariantCount)return false;
 if(kind==20)return ts4emit::createLeaf(dev,gs);
 if(kind>=16&&kind<20)return ts4glass::createLeaf(dev,kind,gs);
 if(kind>=std::size(blobs))return false;
 D3D11_SO_DECLARATION_ENTRY desc={0,"SV_Position",0,0,4,0};
 UINT stride=16;
 return SUCCEEDED(dev->CreateGeometryShaderWithStreamOutput(
   blobs[kind].data,blobs[kind].length,&desc,1,&stride,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,gs));
}
// Keep PS bindings intact. Avoid overriding an occupied GS slot even if
// the game has no active GS. D3D11.1 may bind a window into a larger CB.
struct LeafBindings {
 ID3D11DeviceContext* bound=nullptr;
 bool extraCB=false;
 bool bind(ID3D11DeviceContext* ctx,unsigned kind) {
  if(!ctx||bound||!kind||kind>=leafVariantCount)return false;
  if(kind>=16&&kind<=20){
   if(!(kind==20?ts4emit::bind(ctx):ts4glass::bind(ctx,kind)))return false;
   bound=ctx;
   return true;
  }
  if(kind==29||kind==30)kind-=23; // same t2/s1/b0[12] as 6/7
  if(kind>28)return false;
  const bool grass=kind==3||kind==5||kind==27||kind==28;
  const bool tree=kind==1||(kind>=12&&kind<=14);
  const bool fixedTree=kind==21||kind==22;
  const unsigned rows=kind==25?14:kind==26?15:kind==27?10:kind==28?11:tree?1:grass?9:kind==10||kind==11?7:13;
  const unsigned texture=grass?1:kind==24?4:kind==15||kind==23?3:2;
  ComPtr<ID3D11ShaderResourceView> view;
  ComPtr<ID3D11SamplerState> sample;
  ComPtr<ID3D11Buffer> cb;
  ctx->GSGetShaderResources(0,1,&view);
  ctx->GSGetSamplers(0,1,&sample);
  ctx->GSGetConstantBuffers(0,1,&cb);
  if(view||sample||cb)return false;
  ctx->PSGetShaderResources(texture,1,&view);
  ctx->PSGetSamplers(texture-1,1,&sample);
  ComPtr<ID3D11DeviceContext1> modern;
  ctx->QueryInterface(IID_PPV_ARGS(&modern));
  if(!view||!sample)return false;
  auto read=[&](UINT slot,ComPtr<ID3D11Buffer>& out,UINT& first,UINT& length,UINT need){
   if(modern)modern->PSGetConstantBuffers1(slot,1,&out,&first,&length);
   else ctx->PSGetConstantBuffers(slot,1,&out);
   if(!out)return false;
   D3D11_BUFFER_DESC b{};out->GetDesc(&b);
   return first<=b.ByteWidth/16&&b.ByteWidth/16-first>=need&&(!modern||length>=need);
  };
  UINT start=0,count=0,startWeather=0,countWeather=0;
  ComPtr<ID3D11Buffer> weather;
  if(!fixedTree&&!read(0,cb,start,count,rows))return false;
  if(kind>=25){
   ctx->GSGetConstantBuffers(1,1,&weather);
   if(weather||!read(3,weather,startWeather,countWeather,5))return false;
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC d{};view->GetDesc(&d);
  if(d.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D)return false;
  switch(d.Format){
   case DXGI_FORMAT_BC3_UNORM:case DXGI_FORMAT_BC3_UNORM_SRGB:
   case DXGI_FORMAT_BC1_UNORM:case DXGI_FORMAT_BC1_UNORM_SRGB:
   case DXGI_FORMAT_BC7_UNORM:case DXGI_FORMAT_BC7_UNORM_SRGB:
   case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
   case DXGI_FORMAT_B8G8R8A8_UNORM:case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:break;
   default:return false;
  }
  D3D11_SAMPLER_DESC sampler{};sample->GetDesc(&sampler);
  if(D3D11_DECODE_IS_COMPARISON_FILTER(sampler.Filter))return false;
  ctx->GSSetShaderResources(0,1,view.GetAddressOf());
  ctx->GSSetSamplers(0,1,sample.GetAddressOf());
  auto send=[&](UINT slot,ID3D11Buffer* item,UINT first,UINT length){
   if(modern&&(first||length<4096))modern->GSSetConstantBuffers1(slot,1,&item,&first,&length);
   else ctx->GSSetConstantBuffers(slot,1,&item);
  };
  if(cb)send(0,cb.Get(),start,count);
  if(weather){send(1,weather.Get(),startWeather,countWeather);extraCB=true;}
  bound=ctx;
  return true;
 }
 ~LeafBindings() {
  if(!bound)return;
  ID3D11ShaderResourceView* view=nullptr;
  ID3D11SamplerState* samp=nullptr;
  ID3D11Buffer* cb=nullptr;
  bound->GSSetShaderResources(0,1,&view);
  bound->GSSetSamplers(0,1,&samp);
  bound->GSSetConstantBuffers(0,1,&cb);
  if(extraCB)bound->GSSetConstantBuffers(1,1,&cb);
 }
};
inline bool decodeLeaf(Snapshot& out,const Inverse& inv,const float* src,unsigned n,bool furniture=false,unsigned ps=0,float reach=0) {
 auto& stats=out.stats;
 auto& dest=furniture?out.statics:out.foliage;
 const auto before=dest.size();
 // Facades and fences come through the scenery slots and have a limit of
 // their own, so they cannot use up the room of the furniture.
 const bool holed=furniture&&reach>0;
 auto& kept=holed?stats.holedKept:stats.maskedKept;
 const unsigned most=holed?holedMaxOutput:maskedMaxOutput;
 if(!src||!n||n%3||before%9||n>(holed?3*40960:furniture?maskedMaxVertices:leafMaxVertices)||
    (furniture?kept>most:before/9>leafMaxOutput))return false;
 unsigned partial=0;
 const auto variant=leafVariant(ps);
 const bool fine=furniture&&(variant==29||variant==30);
 const float range2=reach>0?reach*reach:(variant>=12&&variant<=14)||variant==21?48.f*48.f:28.f*28.f;
 for(unsigned i=0;i<n;i+=3,src+=12){
  float xyz[9];
  const bool wide=fine&&src[10]>=65536.f;
  bool valid;
  if(wide){
   auto whole=[](float x,float maxValue){return x>=0&&x<=maxValue&&float(unsigned(x))==x;};
   valid=whole(src[2],16777215.f)&&whole(src[6],16777215.f)&&whole(src[10],131071.f)&&
      (src[2]>0||src[6]>0||src[10]>65536.f);
  }else valid=src[2]>=1&&src[2]<=65535&&src[2]==src[6]&&src[2]==src[10]&&float(unsigned(src[2]))==src[2];
  for(unsigned k=0;k<3&&valid;k++)valid=inv.vertex(src+k*4,false,xyz+k*3,stats);
  if(!valid){dest.resize(before);++stats.invalid;return false;}
  float d2=0;
  for(unsigned k=0;k<3;k++){
   const float lo=(std::min)({xyz[k],xyz[k+3],xyz[k+6]});
   const float hi=(std::max)({xyz[k],xyz[k+3],xyz[k+6]});
   const float d=(std::max)({0.f,lo-inv.cam[k],inv.cam[k]-hi});
   d2+=d*d;
  }
  if(d2>range2)continue;
  const unsigned mask=unsigned(src[2]);
  const auto remaining=furniture?most-kept-(dest.size()-before)/9:leafMaxOutput-dest.size()/9;
  if(wide){
   const auto mid=unsigned(src[6]);
   const unsigned bits[]={mask&65535u,(mask>>16)|((mid&255u)<<8),mid>>8,unsigned(src[10])&65535u};
   if(!ts4glass::detail::appendGrid(xyz,bits,dest,remaining)){
    dest.resize(before);return false;
   }
   ++partial;
   continue;
  }
  if(!ts4alpha::foliage(xyz,mask,dest,remaining)){
   // Discard the whole draw to avoid patchy strips if the budget is spent.
   dest.resize(before);if(!furniture)++stats.leafBudget;return false;
  }
  partial+=(mask!=65535);
 }
 if(furniture){
  (holed?stats.holedCut:stats.maskedCut)+=partial;
  kept+=unsigned((dest.size()-before)/9);
  (holed?stats.holedHit:stats.maskedHit)+=n/3;
 }else{
  stats.leafCut+=partial;
  stats.leafKept+=unsigned((dest.size()-before)/9);
  stats.leafHit+=n/3;
 }
 ++stats.captured;stats.vertices+=n;
 return true;
}
} // namespace gather::detail
