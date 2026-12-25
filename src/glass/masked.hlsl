// SO-only replay of cutout windows and railings. Equivalent input layout and
// original diffuse sample, sampler and PS b0 range. No world texture readback.
Texture2D<float4> diffuse : register(t0);
SamplerState sourceSampler : register(s0);
#if FRAME <= 17
cbuffer Source : register(b0) { float4 material[12]; }
#else
cbuffer Source : register(b0) { float4 material[13]; }
#endif
struct V {
    float4 c0:COLOR0;
#if FRAME == 16
    float4 uv:TEXCOORD0; float3 t1:TEXCOORD1;
    float3 c1:COLOR1; float4 t4:TEXCOORD4;
#else
    float4 c1:COLOR1; float4 t0:TEXCOORD0; float4 uv:TEXCOORD1;
#endif
    float4 t2:TEXCOORD2;
#if FRAME != 18
    float3 t3:TEXCOORD3;
#endif
    float3 t5:TEXCOORD5;
#if FRAME != 19
    float3 t6:TEXCOORD6; float4 t7:TEXCOORD7;
#endif
    float4 pos:SV_Position;
};
struct Output { float4 pos:SV_Position; };

uint accepts(float2 uv) {
    float alpha = diffuse.SampleLevel(sourceSampler,uv,0).w;
#if FRAME <= 17
    return 255.f * alpha >= material[11].w;
#elif FRAME == 18
    return 255.f * alpha >= material[12].w;
#else
    return 255.f * alpha >= material[12].x;
#endif
}

// The 4x4 order and winding match ts4alpha::foliage, applied to each
// quadrant of the 8x8 barycentric grid in turn, including its inverted center.
uint tile(float2 a, float2 b, float2 c) {
    float2 u = (b-a)*.25f, v = (c-a)*.25f;
    float2 step = (u+v)/3.f;
    uint mask = 0, bit = 0;
    [loop] for (int i=0; i<4; ++i) [loop] for (int j=0; j<4-i; ++j) {
        float2 start = a + i*u + j*v;
        mask |= accepts(start+step) << bit++;
        if (i+j<3) mask |= accepts(start+2.f*step) << bit++;
    }
    return mask;
}

[maxvertexcount(3)]
void main(triangle V tri[3], inout TriangleStream<Output> stream) {
    float3 w = float3(tri[0].pos.w, tri[1].pos.w, tri[2].pos.w);
    if (all(w>28.5f) || all(w< -28.5f)) return;
    float2 a=tri[0].uv.xy, b=tri[1].uv.xy, c=tri[2].uv.xy;
    float2 d=.5f*(a+b), e=.5f*(b+c), f=.5f*(c+a);
    uint4 bits = uint4(tile(a,d,f),tile(d,b,e),tile(f,e,c),tile(d,e,f));
    if (!any(bits)) return;
    // 24+24+16 bits fit in three exact integer-valued floats. Clip XYW
    // survive unchanged and no extra vertices or SO bytes are needed.
    uint3 slices = uint3(bits.x | ((bits.y & 255u) << 16u),
                         (bits.y >> 8u) | (bits.z << 8u), bits.w);
    [unroll] for (int k=0; k<3; ++k) {
        Output o; o.pos=tri[k].pos; o.pos.z=float(slices[k]);
        stream.Append(o);
    }
    stream.RestartStrip();
}
