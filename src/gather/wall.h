#pragma once
#include "scene.h"
#include "wall_bytecode.h"
#include <d3d11.h>
#include <wrl/client.h>

namespace gather::detail {
static constexpr unsigned wallStride=48;
inline bool createWallVertex(ID3D11Device* dev,ID3D11VertexShader** out) {
 return SUCCEEDED(dev->CreateVertexShader(wallBytecode,sizeof(wallBytecode),nullptr,out));
}
inline bool createWallOutput(ID3D11Device* dev,ID3D11GeometryShader** out) {
 const D3D11_SO_DECLARATION_ENTRY desc[]={
  {0,"SV_Position",0,0,4,0},{0,"TEXCOORD",0,0,4,0},{0,"TEXCOORD",1,0,4,0}};
 return SUCCEEDED(dev->CreateGeometryShaderWithStreamOutput(wallBytecode,sizeof(wallBytecode),
                       desc,3,&wallStride,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,out));
}

// Each endpoint is compared with the independently captured original shader
// output. Only mark an entire triangle known after all nine coordinates agree.
inline void appendWallPair(Snapshot& s,const float* pairs,unsigned n) {
 const size_t count=s.walls.size()/3;
 const size_t first=count-n;
 s.wallA.resize(count*3);
 s.wallB.resize(count*3);
 s.wallMix.resize(count);
 s.wallKnown.resize(count/3);
 s.wallChoice.resize(count);
 if(!pairs){++s.stats.alternateMisses;return;}
 ++s.stats.alternateDraws;
 for(size_t t=0;t<n;t+=3){
  bool known=true;
  unsigned variable=0,higher=0;
  for(size_t j=t;j<t+3;++j) {
   const float* p=pairs+j*(wallStride/4);
   const float mix=p[3];
   if(!(mix>=-1.e-5f&&mix<=1.00001f)){known=false;continue;}
   const auto low=(std::min)((std::max)(p[7],p[9]),p[10]);
   const auto high=1.f-(std::min)(p[8]>=8?1.f:0.f,p[11]);
   if(!(std::abs((std::min)(low,high)-mix)<1.e-5f))known=false;
   for(unsigned u=7;u<12;u++)if(!std::isfinite(p[u]))known=false;
   for(unsigned k=0;k<3;++k) {
    const float a=p[k],b=p[k+4];
    const double delta=std::abs(a+double(mix)*(double(b)-a)-s.walls[(first+j)*3+k]);
    if(!(std::abs(a)<1.e6f&&std::abs(b)<1.e6f&&delta<=0.0002&&
         (k==1||std::abs(a-b)<=0.0002f)))known=false;
    if(std::isfinite(delta))s.stats.maxAlternateError=(std::max)(s.stats.maxAlternateError,float(delta));
   }
   if(std::abs(p[5]-p[1])>0.0002f)++variable;
   if(p[5]>p[1]+0.0002f)++higher;
  }
  if(!known)continue;
  for(size_t j=t;j<t+3;++j){
   const float* p=pairs+j*(wallStride/4);
   std::copy_n(p,3,s.wallA.data()+3*(first+j));
   std::copy_n(p+4,3,s.wallB.data()+3*(first+j));
   s.wallMix[first+j]=p[3];
   s.wallChoice[first+j]={p[7],p[8],p[9],p[10],p[11]};
  }
  s.wallKnown[(first+t)/3]=1;
  ++s.stats.alternateKnown;
  s.stats.alternateVariable+=variable;
  s.stats.alternateHigh+=higher;
 }
}
} // namespace gather::detail
