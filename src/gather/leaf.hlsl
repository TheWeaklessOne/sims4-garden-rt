// Stream output only. Bind the real PS diffuse SRV, sampler and original
// PS constant range to GS t0, s0, b0 for the duration of this replay.
Texture2D<float4> diffuse : register(t0);
SamplerState diffuseSampler : register(s0);
#if LEAF==29 || LEAF==30
#define FINE_PHONG 1
#if LEAF==29
#undef LEAF
#define LEAF 6
#else
#undef LEAF
#define LEAF 7
#endif
#else
#define FINE_PHONG 0
#endif
#define WINTER_TREE (LEAF==21 || LEAF==22)
#define WEATHER_CUT (LEAF>=25 && LEAF<=28)
#define TREE (LEAF==1 || LEAF==12 || LEAF==13 || LEAF==14 || WINTER_TREE)
#define PHONG (LEAF>=6 && LEAF<=11)
#define EYE_VECTOR (LEAF==1 || LEAF==2 || LEAF==5 || PHONG || LEAF==13 || LEAF==22 || LEAF==26 || LEAF==28)
#if (LEAF >= 12 && LEAF <= 14) || LEAF==21
// Intermediate tree LODs start beyond the usual 28-unit near field.
#define RANGE 48.0
#else
#define RANGE 28.0
#endif
#if WEATHER_CUT
// The original discard subtracts the weather bias after the 255-scale
// threshold. In particular, fully snow-covered grass can disappear.
#if LEAF==25
#define ROW 13
#elif LEAF==26
#define ROW 14
#elif LEAF==27
#define ROW 9
#else
#define ROW 10
#endif
cbuffer PixelMaterial : register(b0) { float4 material[ROW+1]; };
cbuffer PixelWeather : register(b1) { float4 weather[5]; };
#elif TREE
cbuffer PixelMaterial : register(b0) { float4 material[1]; };
#elif LEAF == 10 || LEAF == 11
cbuffer PixelMaterial : register(b0) { float4 material[7]; };
#elif LEAF == 3 || LEAF == 5
cbuffer PixelMaterial : register(b0) { float4 material[9]; };
#else
cbuffer PixelMaterial : register(b0) { float4 material[13]; };
#endif
struct V {
 float4 c0:COLOR0;
#if PHONG
#if LEAF == 6 || LEAF == 7
 float3 uv5:TEXCOORD5;
#else
 float4 c1:COLOR1;
#endif
 float4 uv0:TEXCOORD0;
 float3 normal:TEXCOORD1;
 float2 uv1:TEXCOORD2;
#if LEAF == 7 || LEAF == 8 || LEAF == 10
 float2 dirt:TEXCOORD4;
#endif
 float4 dir:TEXCOORD3;
 float4 uv6:TEXCOORD6;
#else
 float4 c1:COLOR1;
 float4 uv0:TEXCOORD0;
#if TREE
 float4 uv1:TEXCOORD1;
#else
 float2 uv1:TEXCOORD1;
#if WEATHER_CUT
 float snow:TEXCOORD4;
#endif
#endif
 float4 uv2:TEXCOORD2;
 float3 uv3:TEXCOORD3;
#if LEAF==23 || LEAF==24
 float4 uv4:TEXCOORD4;
#endif
#if LEAF != 12 && LEAF != 13
 float3 uv5:TEXCOORD5;
#endif
#if EYE_VECTOR
 float3 dir:TEXCOORD6;
 float4 uv7:TEXCOORD7;
#endif
#endif
 float4 pos:SV_Position;
};
struct Output { float4 pos:SV_Position; };
uint accepts(float2 uv) {
 float alpha=diffuse.SampleLevel(diffuseSampler,uv,0).w;
#if WINTER_TREE
 return alpha>=.9;
#elif WEATHER_CUT
 float threshold=material[ROW].x;
 float bias=material[ROW-1].w*weather[4].w;
 return mad(-bias,255-threshold,mad(alpha,255,-threshold))>=0;
#elif TREE
 return alpha>=material[0].x;
#elif LEAF == 2
 return 255*alpha>=material[12].w;
#elif LEAF == 3
 return 255*alpha>=material[8].x;
#elif LEAF == 10 || LEAF == 11
 return 255*alpha>=material[6].x;
#elif LEAF == 4 || PHONG || LEAF == 23
 return 255*alpha>=material[12].x;
#elif LEAF == 15 || LEAF == 24
 return 255*alpha>=material[12].y;
#else
 return 255*alpha>=material[8].w;
#endif
}
#if FINE_PHONG
// Same barycentric order as the four subtriangles in glass/masked.h.
uint tile(float2 a,float2 b,float2 c) {
 float2 u=(b-a)*.25,v=(c-a)*.25;
 uint mask=0,bit=0;
 [loop] for(int i=0;i<4;i++) [loop] for(int j=0;j<4-i;j++){
  float2 start=a+i*u+j*v, step=(u+v)/3;
  mask|=accepts(start+step)<<bit++;
  if(i+j<3)mask|=accepts(start+2*step)<<bit++;
 }
 return mask;
}
#endif
[maxvertexcount(3)]
void main(triangle V tri[3],inout TriangleStream<Output> stream) {
#if WINTER_TREE
 // Seasonal VS explicitly hides some cards. Their clip XYW is a sentinel,
 // never a world-space triangle one metre in front of the camera.
 [unroll] for(int h=0;h<3;h++)if(all(tri[h].pos==float4(0,0,-10000,1)))return;
#endif
 // Keep back-facing and offscreen geometry. Short variants expose W only.
#if EYE_VECTOR
 float3 lo=min(tri[0].dir.xyz,min(tri[1].dir.xyz,tri[2].dir.xyz));
 float3 hi=max(tri[0].dir.xyz,max(tri[1].dir.xyz,tri[2].dir.xyz));
 float3 nearest=max(0,max(lo,-hi));
 if(dot(nearest,nearest)>RANGE*RANGE)return;
#else
 float3 w=float3(tri[0].pos.w,tri[1].pos.w,tri[2].pos.w);
 if(all(w>RANGE+0.5)||all(w< -RANGE-0.5))return;
#endif
 float2 a=tri[0].uv1.xy;
#if FINE_PHONG
 // Avoid magnifying tiny world-space polygons into degenerate cells.
 // Distant geometry and patches narrower than four texels retain 4x4.
 float3 n=cross(tri[1].dir.xyz-tri[0].dir.xyz,tri[2].dir.xyz-tri[0].dir.xyz);
 float2 b=tri[1].uv1.xy,c=tri[2].uv1.xy;
 uint w,h;
 diffuse.GetDimensions(w,h);
 float2 span=(max(a,max(b,c))-min(a,min(b,c)))*float2(w,h);
 [branch] if(dot(nearest,nearest)<64 && dot(n,n)>1.e-8 && any(span>4)){
  float2 d=.5*(a+b),e=.5*(b+c),f=.5*(c+a);
  uint4 bits=uint4(tile(a,d,f),tile(d,b,e),tile(f,e,c),tile(d,e,f));
  if(!any(bits))return;
  // Keep the 4x4 worst case of 12 decoded triangles per input. The CPU
  // test enumerates every possible 16-bit tile to verify this upper bound.
  uint4 cells=countbits(bits);
  uint4 upper=bits==65535u ? 1u : min(cells,36u-2u*cells);
  [branch] if(upper.x+upper.y+upper.z+upper.w<=12){
   // Mark the 64-bit payload in spare bit 16 of clip.z on vertex two.
   // Solid and distant faces retain the ordinary compact format.
   uint3 chunks=uint3(bits.x|((bits.y&255u)<<16u),(bits.y>>8u)|(bits.z<<8u),bits.w|65536u);
   if(all(bits==65535u))chunks=65535u;
   [unroll] for(int m=0;m<3;m++){
    Output o;o.pos=tri[m].pos;o.pos.z=float(chunks[m]);stream.Append(o);
   }
   stream.RestartStrip();
   return;
  }
 }
#endif
 float2 u=(tri[1].uv1.xy-a)*0.25;
 float2 v=(tri[2].uv1.xy-a)*0.25;
 uint mask=0,bit=0;
 [unroll] for(int i=0;i<4;i++) [unroll] for(int j=0;j<4-i;j++){
  float2 start=a+i*u+j*v, step=(u+v)/3;
  mask|=accepts(start+step)<<bit++;
  if(i+j<3)mask|=accepts(start+2*step)<<bit++;
 }
 if(!mask)return;
 [unroll] for(int k=0;k<3;k++){
  Output o;
  // No rasterized stream. Only XYW are used by the CPU inverse and
  // every 16-bit mask fits exactly in the otherwise unused clip Z.
  o.pos=tri[k].pos;
  o.pos.z=float(mask);
  stream.Append(o);
 }
 stream.RestartStrip();
}
