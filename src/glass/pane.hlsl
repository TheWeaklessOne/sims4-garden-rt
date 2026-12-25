// Nearest transparent surface of the main view. Only our private depth
// buffer is written. The final main-view depth is tested in surface.hlsli.
#define HAS_OVERLAY (PANE == 13 || PANE == 14 || PANE == 17 || PANE == 18)
struct V {
#if PANE == 1
    float4 c0:COLOR0; float4 uv:TEXCOORD0; float3 sun:TEXCOORD1;
    float3 c1:COLOR1; float4 t4:TEXCOORD4;
    float4 normal:TEXCOORD2; float3 t5:TEXCOORD5; float3 t6:TEXCOORD6;
    float4 tangent:TEXCOORD7;
#elif PANE <= 3
    float4 c0:COLOR0; float4 c1:COLOR1; float4 t0:TEXCOORD0;
    float4 uv:TEXCOORD1; float4 normal:TEXCOORD2; float3 t5:TEXCOORD5;
#if PANE == 2
    float3 t6:TEXCOORD6; float4 tangent:TEXCOORD7;
#endif
#elif PANE <= 9
    float4 c0:COLOR0;
#if PANE <= 6
    float4 c1:COLOR1; float4 t0:TEXCOORD0;
#else
    float3 t5:TEXCOORD5;
#endif
    float3 normal:TEXCOORD1; float2 uv:TEXCOORD2;
    float4 t3:TEXCOORD3; float4 tangent:TEXCOORD6;
#elif PANE >= 11
    float4 c0:COLOR0; float3 t5:TEXCOORD5; float4 t0:TEXCOORD0;
    float3 normal:TEXCOORD1; float2 uv:TEXCOORD2;
#if HAS_OVERLAY
    float2 dirtUV:TEXCOORD4;
#endif
    float4 t3:TEXCOORD3; float4 tangent:TEXCOORD6;
#else
    float4 normal:TEXCOORD0; centroid float3 uv:TEXCOORD1;
    float4 t3:TEXCOORD3; float4 t4:TEXCOORD4; float4 c0:COLOR0;
#endif
    float4 pos:SV_Position;
};
#if HAS_OVERLAY
Texture2D<float4> diffuse:register(t2), dirt:register(t3), bump:register(t4), specular:register(t5);
SamplerState sourceSampler:register(s1), dirtSampler:register(s2), bumpSampler:register(s3), specSampler:register(s4);
#elif PANE == 1 || PANE >= 11
Texture2D<float4> diffuse:register(t2), bump:register(t3), specular:register(t4);
SamplerState sourceSampler:register(s1), bumpSampler:register(s2), specSampler:register(s3);
#elif PANE == 3
Texture2D<float4> diffuse:register(t1);
SamplerState sourceSampler:register(s0);
#elif PANE <= 6
Texture2D<float4> diffuse:register(t1), bump:register(t2), specular:register(t3);
SamplerState sourceSampler:register(s0), bumpSampler:register(s1), specSampler:register(s2);
#elif PANE <= 9
Texture2D<float4> diffuse:register(t0), bump:register(t1), specular:register(t2);
SamplerState sourceSampler:register(s0), bumpSampler:register(s1), specSampler:register(s2);
#else
Texture2D<float4> diffuse:register(t1);
SamplerState sourceSampler:register(s1);
#endif
#if PANE != 3 && PANE != 10
cbuffer Source : register(b0) { float4 material[ROWS]; }
#endif

struct Out { float4 payload:SV_Target0; float nearest:SV_Depth; };
Out main(V p) {
    float2 uv=p.uv.xy;
    float a=diffuse.Sample(sourceSampler,uv).a;
    float opacity=a;
#if HAS_OVERLAY
    float stain=dirt.Sample(dirtSampler,p.dirtUV).a;
    opacity=lerp(a,1.f,stain);
#endif
    float3 n=p.normal.xyz;
    if (!(dot(n,n)>1.e-10f) || !(p.pos.w>=.015625f && p.pos.w<=256.f)) discard;
    n=normalize(n);
#if PANE == 5 || PANE == 6 || PANE == 8 || PANE == 9 || PANE >= 15
    if (opacity<material[0].x) discard;
#endif
#if PANE >= 2 && PANE <= 6
    // Native fog raises output alpha as the surface fades to the fog color.
    // It should not turn into a stronger mirror.
    a *= 1.f-saturate(p.c1.a);
#endif
#if PANE == 10
    // OverlayTexture alpha, world-space lens normal. Protect readability.
    float amount=.25f*a;
#elif PANE == 3
    // Low LOD instancedGlass has no spec or normal maps at all.
    float amount=.5f*a;
#else
    float4 m=specular.Sample(specSampler,uv);
    float gain=dot(material[SPEC_ROW].rgb,float3(.3f,.59f,.11f));
    float amount=saturate(gain*m.g)*a;
#if HAS_OVERLAY
    // Original PhongAlpha increases total opacity under an overlay. It
    // already contributes that color and its own native highlight. Limit
    // only the extra DXR reflection to the still-exposed fraction of glass.
    amount *= 1.f-stain;
#endif
    // The title reads normal WZ and uses negative handed bitangent.
    float2 detail=bump.Sample(bumpSampler,uv).wz*(255.f/127.f)-(132.f/127.f);
    float3 t=p.tangent.xyz, b=cross(n,t)*p.tangent.w;
    float3 mapped=n*sqrt(saturate(1.f-dot(detail,detail)))+(t*detail.x-b*detail.y)*BUMP_GAIN;
    if (!(dot(mapped,mapped)>1.e-10f)) discard;
    n=normalize(mapped);
#endif
    if (!(amount>=0.f && amount<=1.f) || !all(isfinite(n))) discard;
    uint strength=uint(round(sqrt(amount)*15.f));
    // A solid stain can explicitly cover the reflection of a more distant
    // pane. Keep its private depth but publish no reflection at that pixel.
    // A transparent texel, including a cutout, must instead leave it intact.
    if (!strength && opacity<.998f) discard;
    float2 oct=n.xy/dot(abs(n),1.f);
    if (n.z<0.f) oct=(1.f-abs(oct.yx))*float2(oct.x>=0.f?1.f:-1.f,oct.y>=0.f?1.f:-1.f);
    // Oct encoding never emits zero in R (range [1,255]). For a flat
    // cardinal/diagonal window encode its unoriented plane exactly and
    // spend six otherwise unused bits on depth. This removes depth bands
    // where wall and glass are separated by just a few millimetres.
    float2 encoded=round(oct*127.f)+128.f;
    float logW=6.f+log2(p.pos.w);
    uint q=uint(round(logW*292.f));
    float2 h=abs(n.xz);
    if (abs(n.y)<.00075f && min(min(h.x,h.y),abs(h.x-h.y))<.00075f) {
        uint orientation=h.x<.00075f ? 0u : h.y<.00075f ? 1u : n.x*n.z>0.f ? 2u : 3u;
        uint preciseW=uint(round(logW*18688.f));
        q=preciseW>>6u;
        encoded=float2(0.f,float((orientation<<6u)|(preciseW&63u)));
    }
    Out result;
    result.payload=float4(encoded, float(q&255u),
                          float((q>>8u)|(strength<<4u))) / 255.f;
    result.nearest=logW*(1.f/14.f);
    return result;
}
