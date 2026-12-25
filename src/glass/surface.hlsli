// RGBA8_UNORM. Game glass never goes into the opaque acceleration structure.
// A cleared texel is invalid even for a ray looking out at clear depth.
#ifndef TS4_GLASS_SURFACE
#define TS4_GLASS_SURFACE
Texture2D<float4> glassTex : register(t8);

// A dust pile, a spill or a print uses the program of appliance glass, and its
// haze reaches every corner of the quad. Glass has a gap behind it. A nearly
// horizontal sheet resting on the visible surface belongs to that surface, the
// layers replay already took its opacity from the material.
bool restsOnSurface(uint2 oct, float surfW, float w) {
    float2 xy=(float2(oct)-128.f)/127.f;
    float z=1.f-abs(xy.x)-abs(xy.y);
    float y=z<0.f ? 1.f-abs(xy.x) : abs(xy.y);
    float x=z<0.f ? 1.f-abs(xy.y) : abs(xy.x);
    return y*y>.36f*(x*x+y*y+z*z) && w>0.f && surfW>w*(1.f-.0026f)-.01f;
}

bool decodeGlass(uint4 code, float w, out float surfW, out float amount) {
    // Match glass/pane.hlsl. Maximum relative half-bin errors are 0.00119
    // for general normals and 0.0000186 for flat vertical panes.
    uint q = code.b | ((code.a & 15u) << 8u);
    amount = float(code.a >> 4u) / 15.f;
    amount *= amount;
    bool flat=code.r==0u;
    float depthIndex=float(q)+(flat ? float(code.g&63u)/64.f : 0.f);
    surfW = exp2(depthIndex / 292.f - 6.f);
    // Compare against the final main-view depth. Some glass writes it, some
    // doesn't. The private depth test already selected the nearest glass.
    // Include a small allowance for conversion from the game's D24 depth.
    float tolerance=flat ? .00004f + .000002f*max(0.f,w) : .0013f;
    if (!flat && restsOnSurface(code.rg,surfW,w)) return false;
    return amount > 0.f && (w <= 0.f || surfW <= w*(1.f+tolerance) + .00008f);
}

bool glassInFront(uint2 pixel, float w, out float surfW, out float amount) {
    return decodeGlass(uint4(round(glassTex[pixel] * 255.f)), w, surfW, amount);
}

bool glassSurface(uint2 pixel, float3 viewDirection, float w, out float3 normal,
                  out float surfW, out float amount) {
    uint4 code = uint4(round(glassTex[pixel] * 255.f));
    normal = 0.f;
    if (!decodeGlass(code, w, surfW, amount)) return false;
    if (code.r==0u) {
        uint axis=code.g>>6u;
        float3 flat=axis==0u ? float3(0,0,1) : axis==1u ? float3(1,0,0) :
                    float3(.70710678f,0,axis==2u?.70710678f:-.70710678f);
        normal=dot(flat,viewDirection)>0.f ? -flat : flat;
        return true;
    }
    float2 xy = (float2(code.rg) - 128.f) / 127.f;
    float3 n = float3(xy, 1.f - abs(xy.x) - abs(xy.y));
    float t = saturate(-n.z);
    n.xy += float2(n.x >= 0.f ? -t : t, n.y >= 0.f ? -t : t);
    normal = normalize(dot(n, viewDirection) > 0.f ? -n : n);
    return true;
}
#endif
