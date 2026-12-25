#pragma once

namespace ts4screen {
// Last RGB-only scene pass. The host enables this only on a continuous, static
// camera with a valid previous material. Never touch the NGX history or alpha.
inline constexpr char materialEventPS[] = R"hlsl(
Texture2D<float4> finalScene : register(t0);
Texture2D<float4> litScene : register(t1);
Texture2D<float4> currentMaterial : register(t2);
Texture2D<float4> previousMaterial : register(t3);
Texture2D<float2> velocity : register(t4);
Texture2D<float> geometricDepth : register(t5);
Texture2D<float4> glassLayer : register(t6);
Texture2D<float4> hydroLayer : register(t7);
SamplerState linearClamp : register(s0);
cbuffer EventParams : register(b0) {
 uint2 inputSize; uint2 fullSize;
 float2 jitter; float2 lastJitter;
 float projectionA; float projectionB; uint hasGlass; uint hasHydro;
};
float largest(float3 v) { return max(v.r,max(v.g,v.b)); }
uint tag(float4 m) {
 uint2 ba=uint2(round(m.ba*255.f));
 return ba.x|(ba.y<<8u);
}
bool inside(int2 p) { return all(p>=1) && all(p<int2(inputSize)-1); }

// Same depth rules as glass/surface.hlsli and hydro/layer.hlsli. A neighbouring
// pane alone is not a veto. Flat mirrors write Z, water and some panes do not.
bool covered(int2 p,float w) {
 bool pane=false, hydro=false;
 if (hasGlass!=0u) {
  uint4 code=uint4(round(glassLayer.Load(int3(p,0))*255.f));
  if ((code.a>>4u)!=0u) {
   uint q=code.b|((code.a&15u)<<8u);
   bool vertical=code.r==0u;
   float index=float(q)+(vertical?float(code.g&63u)/64.f:0.f);
   float paneW=exp2(index/292.f-6.f);
   float tol=vertical?.00004f+.000002f*w:.0013f;
   pane=paneW<=w*(1.f+tol)+.00008f;
  }
 }
 if (hasHydro!=0u) {
  float signedW=hydroLayer.Load(int3(p,0)).x;
  float z=abs(signedW);
  hydro=!isfinite(z);
  if (z>.01f && z<1.e4f) {
   float tol=max(.002f,z*.0009f);
   hydro=signedW<0.f ? abs(z-w)<=tol : z<=w+tol;
  }
 }
 return pane||hydro;
}

// BA stores kind:3 | log2(W):13. Both samples must agree with the
// current corrected hardware depth, for each tap, in either Z convention.
bool support(int2 p,uint c,uint h,uint kind,out float w) {
 w=0.f;
 if ((c>>13u)!=kind || (h>>13u)!=kind || abs(int(c)-int(h))>1) return false;
 float z=geometricDepth.Load(int3(p,0));
 if (!(z>0.f && z<1.f) || abs(z-projectionA)<1.e-8f) return false;
 w=projectionB/(z-projectionA);
 if (!(w>0.f && w<=128.f)) return false;
 float2 stored=exp2(float2(c&8191u,h&8191u)/512.f-6.f);
 if (!all(abs(stored-w)<=max(.002f,w*.0017f))) return false;
 float2 flow=velocity.Load(int3(p,0));
 return all(abs(flow)<=.25f);
}
float4 apply(uint2 p) {
 float4 original=finalScene.Load(int3(p,0));
 float2 grid=(float2(p)+.5f)*float2(inputSize)/float2(fullSize);
 float2 sampleAt=grid+jitter;
 int2 a=int2(floor(sampleAt)), b=int2(floor(grid+lastJitter));
 if (!inside(a) || !inside(b)) return original;
 float4 first=currentMaterial.Load(int3(a,0));
 float4 last=previousMaterial.Load(int3(b,0));
 [branch] if (abs(first.r-last.r)<=15.5f/255.f) return original;
 uint c=tag(first), kind=c>>13u;
 if (kind!=1u && kind!=3u && kind!=4u) return original;
 float w;
 if (!support(a,c,tag(last),kind,w)) return original;
 if (covered(a,w)) return original;
 float3 center=litScene.Load(int3(a,0)).rgb;
 float peak=largest(center);
 if (!(peak>=8.f/255.f && peak<=240.f/255.f)) return original;
 float3 lo=center, hi=center;
 float2 mn=float2(first.r,last.r), mx=mn;
 // Only a uniform, one-directional jump on the same flat surface is eligible.
 [loop] for (uint k=0;k<9u;k++) {
  if (k==4u) continue;
  int2 d=int2(k%3u,k/3u)-1;
  float4 m=currentMaterial.Load(int3(a+d,0));
  float4 h=previousMaterial.Load(int3(b+d,0));
  float tapW;
  if (!support(a+d,tag(m),tag(h),kind,tapW)) return original;
  if (abs(tapW-w)>max(.01f,.0125f*w)) return original;
  float2 pair=float2(m.r,h.r);
  mn=min(mn,pair); mx=max(mx,pair);
  // Subpixel jitter can shift opposite sides of a two-texel edit into
  // a false 3x3 match. Complete the old footprint at current addresses.
  // Overlap is already in mn.y/mx.y. At most five extra loads are needed.
  [branch] if (any(abs(a+d-b)>1)) {
   float4 old=previousMaterial.Load(int3(a+d,0));
   uint oldTag=tag(old);
   if ((oldTag>>13u)!=kind || abs(int(oldTag)-int(tag(m)))>1) return original;
   mn.y=min(mn.y,old.r); mx.y=max(mx.y,old.r);
  }
  if (max(mn.x-mx.y,mn.y-mx.x)<=15.5f/255.f) return original;
  float3 value=litScene.Load(int3(a+d,0)).rgb;
  lo=min(lo,value); hi=max(hi,value);
  if (largest(hi-lo)>12.f/255.f) return original;
 }
 float3 current=litScene.SampleLevel(linearClamp,sampleAt/float2(inputSize),0).rgb;
 float3 delta=current-original.rgb;
 float size=largest(abs(delta));
 if (!all(isfinite(delta)) || !(size>2.5f/255.f && size<=32.f/255.f)) return original;
 // Limit the largest change to 8/255 on floors, 2/255 on objects.
 // Keep 0.07 code for FP16 round-to-nearest below 1.0.
 float limit=(kind==1u?7.93f:1.93f)/255.f;
 return float4(original.rgb+delta*min(.5f,limit/size),original.a);
}
float4 pixel(float4 p : SV_Position) : SV_Target { return apply(uint2(p.xy)); }
)hlsl";
} // namespace ts4screen
