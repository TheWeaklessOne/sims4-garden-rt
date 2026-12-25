#include "encoding.hlsli"

// Signatures must match the shipped VS outputs, including registers whose
// values the capture does not use.
struct Water {
    float4 position:SV_POSITION;
    float4 waves:TEXCOORD0;
    float4 eye:TEXCOORD1;
    float2 uv:TEXCOORD2;
#if GARDEN_RAIN
    float4 drops:TEXCOORD4;
#else
    float3 normal:TEXCOORD4;
#endif
    float4 tangent:TEXCOORD3;
    float4 fog:TEXCOORD5;
    float4 shadow:TEXCOORD6;
    float4 tint:COLOR0;
    float3 sky:COLOR1;
    float4 projection:TEXCOORD7;
};
struct Bank {
    float4 position:SV_POSITION;
    float4 eye:TEXCOORD1;
    float2 uv:TEXCOORD2;
    float3 normal:TEXCOORD4;
    float4 fog:TEXCOORD5;
    float4 shadow:TEXCOORD6;
    float4 tint:COLOR0;
    float3 sky:COLOR1;
};
struct Mirror {
    float4 position:SV_POSITION;
    float3 normal:TEXCOORD0;
    float3 eye:TEXCOORD1;
    float2 uv:TEXCOORD2;
};

#if GARDEN_RAIN
Texture2D<float4> rainMap:register(t1);
Texture2D<float4> diffuse:register(t2);
Texture2D<float4> reflectionMap:register(t3);
Texture2D<float4> waveMap:register(t4);
SamplerState rainSampler:register(s0);
SamplerState baseSampler:register(s1);
SamplerState projectionSampler:register(s2);
SamplerState waveSampler:register(s3);
cbuffer Weather:register(b4) { float4 weather; }
#else
Texture2D<float4> diffuse:register(t1);
Texture2D<float4> reflectionMap:register(t2);
Texture2D<float4> waveMap:register(t3);
SamplerState baseSampler:register(s0);
SamplerState projectionSampler:register(s1);
SamplerState waveSampler:register(s2);
#endif
cbuffer Material:register(b0) { float4 material[11]; }
cbuffer Shore:register(b3) { float4 shore[10]; }

// The original 0xb34948f3 PS combines two scrolling normal samples. Match
// its WZ/ZW swizzles and preserve the *actual* selected Garden coefficients.
// This replay writes only the observation buffer, never the game color.
float4 waterPS(Water p):SV_Target0 {
    float2 a=waveMap.Sample(waveSampler,p.waves.xy).wz*(255.f/127.f)-132.f/127.f;
    float2 b=waveMap.Sample(waveSampler,p.waves.zw).zw*(255.f/127.f)-132.f/127.f;
    float2 xz=material[10].y*(a+b.yx);
    float y=sqrt(saturate(1.f-dot(a,a)))+sqrt(saturate(1.f-dot(b,b)));
    float3 n=float3(xz.x,y,xz.y);
    float rain=0.f;
#if GARDEN_RAIN
    // 0xaa15e0e1 mixes two expanding rings into the unnormalized waves.
    // The projected reflection moves to t3. Neither the additive glint
    // nor the rain darkening belongs in our replacement coefficient.
    float4 d=rainMap.Sample(rainSampler,p.drops.xy);
    float4 e=rainMap.Sample(rainSampler,p.drops.zw);
    float2 size=float2(d.z,e.z);
    float2 cycle=4.f*(frac(float2(d.w,e.w)-1.5f*weather.x)-.5f*size);
    float2 rings=size*size*(1.f-saturate(abs(cycle)))*shore[0].w;
    rain=saturate(2.f*(rings.x+rings.y));
    float2 offsetA=(d.xy*4.f-2.f)*(cycle.x*rings.x);
    float2 offsetB=(e.xy*4.f-2.f)*(cycle.y*rings.y);
    n=lerp(n,float3(offsetA.x+offsetB.x,1.f,offsetA.y+offsetB.y),rain);
#endif
    n=normalize(n);
    float w=p.projection.w;
    float f=1.f-dot(n,normalize(p.eye.xyz));
    float weight=(saturate(f*f*f+material[8].x)+.5f*rain)*material[9].z;
    float2 offset=n.xz*material[9].y;
#if GARDEN_WATER
    // See TS4Water::build in frame/water.h. Apply once to the measured coefficient.
    offset*=.83f;
    weight=saturate(weight+weight*(.44f-.44f*weight));
#endif
    float3 stock=reflectionMap.Sample(projectionSampler,(p.projection.xy+offset*w)/w).rgb;
    float alpha=saturate(diffuse.Sample(baseSampler,p.uv).a*material[0].w*p.tint.w);
    if (!(alpha>.003f && w>.01f && w<10000.f && n.y>0.f)) discard;
    return hydroEncode(w,n,stock,alpha*(1.f-saturate(p.fog.w))*weight);
}

// 0x26dd301e has no t2. Protect its pixels from opaque effects without
// inventing a reflective term or suppressing the native animation.
float4 bankPS(Bank p):SV_Target0 {
    float alpha=diffuse.Sample(baseSampler,p.uv).a*material[0].w*p.tint.w*shore[9].z;
    float w=p.shadow.w;
    if (!(alpha>.003f && w>.01f && w<10000.f)) discard;
    return float4(w,0,0,0);
}

float4 mirrorPS(Mirror p):SV_Target0 {
    float w=p.position.w;
    if (!(w>.01f && w<10000.f)) discard;
    float3 n=p.normal*rsqrt(max(1.e-12f,dot(p.normal,p.normal)));
    if (dot(n,p.eye)<0.f) n=-n;
    return float4(-w,n);
}
