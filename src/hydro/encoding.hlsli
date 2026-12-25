#ifndef GARDEN_HYDRO_ENCODING
#define GARDEN_HYDRO_ENCODING

// One unfiltered half4 layer. X stores signed camera W: negative for
// FlatMirror, positive for water, zero for sky or opaque geometry.
// YZW on a mirror are its WS normal. For water each half carries 15 bits,
// mapped to normal finite half values only (safe even with FTZ enabled).
// The upper seven store a channel of the sampled reflection map. The lower
// eight hold X/Z slope or the effective stock contribution after blending.
float3 hydroPack(uint3 code) {
    uint3 bits=((code&0x3fffu)+0x0400u)|((code&0x4000u)<<1);
    return f16tof32(bits);
}
uint3 hydroUnpack(float3 encoded) {
    uint3 bits=f32tof16(encoded);
    return ((bits&0x7fffu)-0x0400u)|((bits&0x8000u)>>1);
}
float4 hydroEncode(float w,float3 n,float3 stock,float strength) {
    uint3 color=uint3(round(saturate(stock)*127.f));
    // Reserve more precision for the small slopes of a quiet surface.
    float2 slope=sign(n.xz)*sqrt(saturate(abs(n.xz)));
    uint3 aux=uint3(round(slope*127.f+127.f),round(saturate(strength)*255.f));
    return float4(w,hydroPack((color<<8)|aux));
}
void hydroDecode(float4 h,out float3 n,out float3 stock,out float strength) {
    uint3 code=hydroUnpack(h.yzw);
    stock=float3(code>>8)*(1.f/127.f);
    strength=float(code.z&255u)*(1.f/255.f);
    float2 slope=(float2(code.xy&255u)-127.f)*(1.f/127.f);
    n.xz=slope*abs(slope);
    n.y=sqrt(saturate(1.f-dot(n.xz,n.xz)));
}

#endif
