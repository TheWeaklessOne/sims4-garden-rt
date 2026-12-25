// Stream output of plants, fences and facades with holes. V, EYE, UV and
// AMOUNT are generated from the signatures of the game's own programs, the
// opacity test comes from the disassembled discard.
Texture2D<float4> picture : register(t0);
Texture2D<float4> branch : register(t1);
SamplerState pictureSampler : register(s0);
SamplerState branchSampler : register(s1);
cbuffer Material : register(b0) { float4 material[256]; };
cbuffer Weather : register(b1) { float4 weather[8]; };
cbuffer Recipe : register(b2) {
 uint form;      // 0 texture, 1 snow, 2 season
 uint scaleAt;   // constant which multiplies alpha, or 65535 for none
 uint limitAt;   // constant threshold, or 65535 for the literal below
 uint biasAt;    // strength of the snow bias
 float scale,limit,range; uint steep;
};
struct Output { float4 pos:SV_Position; };
float at(uint code) { return material[code>>2][code&3]; }
uint accepts(float2 uv,float amount) {
 float a=picture.SampleLevel(pictureSampler,uv,0).w;
#if defined(AMOUNT)
 // The leaves fall one by one. A bare branch has a picture of its own or
 // is the nearly opaque part of the same picture.
 float left=saturate(mad(amount,a,a-weather[3].y));
 float b=branch.SampleLevel(branchSampler,uv,0).w;
 float rest=steep ? max((a-.98)*100,left)-.1 : left-.1+b;
#else
 float k=scaleAt==65535?scale:scale*at(min(scaleAt,1023));
 float t=limitAt==65535?limit:at(min(limitAt,1023));
 float rest=mad(a,k,-t);
 [flatten] if(form==1) rest=mad(-at(min(biasAt,1023))*weather[4].w,255-t,rest);
#endif
 return rest>=0?1u:0u;
}
[maxvertexcount(3)]
void main(triangle V tri[3],inout TriangleStream<Output> stream) {
 // A program hides cards out of season behind this position.
 [unroll] for(int h=0;h<3;h++)if(all(tri[h].P0==float4(0,0,-10000,1)))return;
#if defined(EYE)
 float3 lo=min(tri[0].EYE.xyz,min(tri[1].EYE.xyz,tri[2].EYE.xyz));
 float3 hi=max(tri[0].EYE.xyz,max(tri[1].EYE.xyz,tri[2].EYE.xyz));
 float3 nearest=max(0,max(lo,-hi));
 if(dot(nearest,nearest)>range*range)return;
#else
 float3 w=float3(tri[0].P0.w,tri[1].P0.w,tri[2].P0.w);
 if(all(w>range+.5)||all(w< -range-.5))return;
#endif
 float2 a=tri[0].UV,u=(tri[1].UV-a)*.25,v=(tri[2].UV-a)*.25;
#if defined(AMOUNT)
 float a0=tri[0].AMOUNT,a1=(tri[1].AMOUNT-a0)*.25,a2=(tri[2].AMOUNT-a0)*.25;
#else
 float a0=0,a1=0,a2=0;
#endif
 // Same order of the 16 parts as gather/leaf.hlsl.
 uint mask=0,bit=0;
 [loop] for(int i=0;i<4;i++) [loop] for(int j=0;j<4-i;j++){
  float2 start=a+i*u+j*v,step=(u+v)/3;
  float s0=a0+i*a1+j*a2,s1=(a1+a2)/3;
  mask|=accepts(start+step,s0+s1)<<bit++;
  if(i+j<3)mask|=accepts(start+2*step,s0+2*s1)<<bit++;
 }
 if(!mask)return;
 [unroll] for(int k=0;k<3;k++){
  Output o;
  o.pos=tri[k].P0;
  o.pos.z=float(mask);
  stream.Append(o);
 }
 stream.RestartStrip();
}
