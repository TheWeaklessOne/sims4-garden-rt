#pragma once
namespace ts4reflection::detail {
inline constexpr char source[] = R"hlsl(
cbuffer Params : register(b0) {
    float4 rayX, rayY, rayZ;                // current inverse camera rows
    float4 oldX, oldY, oldZ;                // previous inverse camera rows
    float4 projectionX, projectionY, projectionW;
    float4 raster;                          // width,height,current jitter
    float4 historyState;                    // previous jitter, current A,B
    float4 shift;                           // eye delta; w=0 seed, -1 validate, +1 also correct
};
Texture2D<float4> witness : register(t0);
Texture2D<uint> previous : register(t1);
Texture2D<float> depthTex : register(t2);
Texture2D<float2> inputMV : register(t3);
RWTexture2D<float2> outputMV : register(u0);
RWTexture2D<uint> validated : register(u1);

float2 rounded(float2 v) {
    uint2 bits = asuint(abs(v));
    uint2 result = (bits + 0xfffU + ((bits >> 13) & 1U)) & 0xffffe000U;
    float2 norm = asfloat(result | (asuint(v) & 0x80000000U));
    return abs(v) < 0.00006103515625 ? round(v*16777216.)/16777216. : norm;
}

bool valid(float4 w) {
    uint kind = uint(w.w) & 15u;
    return all(isfinite(w)) && w.x > .01f && w.x <= 128.f && w.y > w.x && w.y <= 512.f &&
           w.z > .01f && w.z <= 1.f && w.w == floor(w.w) && w.w > 0.f && w.w < 96.f &&
           (kind == 1u || kind == 2u || kind == 3u || kind == 4u || w.w == 37.f || kind == 7u);
}

float3 project(float3 v) {
    return float3(dot(v,projectionX.xyz),dot(v,projectionY.xyz),dot(v,projectionW.xyz));
}

// Two alternating R32_UINT images use the space of one RGBA16F copy.
// Each word stores axis + tag (6 bits), log W for the receiver and the
// virtual endpoint (11+10), then a 5-bit confidence ceiling. The previous
// depths only reject bad matches. Motion uses the current FP16 depth.
uint packHistory(float4 v) {
    uint code = uint(v.w);
    uint tag = code & 15u;
    uint key = ((code >> 4u) << 3u) | tag;
    uint2 depths = uint2(round((log2(v.xy)+7.f) * float2(2047.f/14.f,1023.f/16.f)));
    return key | (depths.x << 6u) | (depths.y << 17u) | (uint(ceil(v.z*31.f)) << 27u);
}

float4 unpackHistory(uint code) {
    uint tag = code & 7u;
    uint kind = ((code & 56u) << 1u) | tag;
    float2 depths = float2((code >> 6u) & 2047u,(code >> 17u) & 1023u);
    return float4(exp2(depths * float2(14.f/2047.f,16.f/1023.f)-7.f),float(code >> 27u)/31.f,float(kind));
}

bool sameHistory(uint a, uint b) {
    return (a & 63u) == (b & 63u) &&
        abs(int((a >> 6u) & 2047u) - int((b >> 6u) & 2047u)) <= 5 &&
        abs(int((a >> 17u) & 1023u) - int((b >> 17u) & 1023u)) <= 3;
}

bool onReceiver(float primary, int2 location, out float w) {
    float z = depthTex[location];
    w = historyState.w / (z-historyState.z);
    return z > 0.f && z < 1.f && w > .01f && w < 130.f && abs(primary-w) <= max(.003f,.003f*w);
}

bool sameReceiver(float4 a, int2 location) {
    float4 b = witness[location];
    float w;
    return a.w == b.w && b.z > .01f && onReceiver(b.x,location,w) && abs(a.x-b.x) < max(.005f,.023f*a.x) &&
           abs(a.y-b.y) < max(.02f,.034f*a.y);
}

float2 resolve(uint2 p, float2 base, float4 hit, float w, inout uint record) {
    float2 size = raster.xy;
    float2 scale = size * float2(.5f,-.5f);
    float2 here = float2(p)+.5f-raster.zw;
    float3 ndc = float3((here-size*.5f)/scale,1.f);
    float3 dir = float3(dot(rayX.xyz,ndc),dot(rayY.xyz,ndc),dot(rayZ.xyz,ndc));
    float3 oldBase = project(shift.xyz+dir*w);
    if (!(oldBase.z > .01f)) { record = 0u; return base; }
    float2 carrier = (oldBase.xy/oldBase.z-ndc.xy)*scale;
    // Exclude independent actor/wind vectors from BOTH the current resolve
    // and the next frame's evidence, even if a stale witness has the same Z.
    if (!all(isfinite(base)) || any(abs(base-carrier) > .007f+.001f*abs(carrier))) {
        record = 0u;
        return base;
    }
    if (shift.w < 0.f) return base;
    float3 virtualClip = project(shift.xyz+dir*hit.y);
    if (!(virtualClip.z > .01f)) return base;
    float2 reflected = (virtualClip.xy/virtualClip.z-ndc.xy)*scale;
    float error = length(reflected-base);
    float limit = max(4.f, size.y*.0075f);
    if (!(error > .02f && error < limit && all(abs(reflected) < size*.25f))) return base;

    float2 oldRaster = here+historyState.xy;
    float2 location = oldRaster+reflected;
    if (any(location < 1.f) || any(location >= size-1.f)) return base;
    int2 q = int2(location);
    uint saved = previous[q];
    if (saved == 0u) return base;
    float4 last = unpackHistory(saved);
    if (hit.w != last.w || abs(virtualClip.z-last.y) > max(.018f,.0205f*virtualClip.z)) return base;

    // Compare points on the same physical receiver in the old eye frame.
    // The points may slide tangentially. The admitted dominant normal has
    // |n[axis]| >= .995, so the possible tilt contributes at most .101.
    uint axis = uint(hit.w) >> 5u;
    float3 oldNDC = float3((float2(q)+.5f-historyState.xy-size*.5f)/scale,1.f);
    float3 oldDir = float3(dot(oldX.xyz,oldNDC),dot(oldY.xyz,oldNDC),dot(oldZ.xyz,oldNDC));
    float3 slide = shift.xyz+dir*hit.x-oldDir*last.x;
    float tolerance = max(.0025f,.004f*hit.x) + .101f*min(.20f,length(slide));
    if (!(abs(slide[axis]) <= tolerance)) return base;

    // All four sides of the current pixel must be on the same reflected
    // patch. Out-of-range loads read zero and thus also reject the border.
    int2 at = int2(p);
    if (!sameReceiver(hit,at+int2(-1,0)) || !sameReceiver(hit,at+int2(1,0)) ||
        !sameReceiver(hit,at+int2(0,-1)) || !sameReceiver(hit,at+int2(0,1))) return base;
    if (!sameHistory(saved,previous[q+int2(-1,0)]) || !sameHistory(saved,previous[q+int2(1,0)]) ||
        !sameHistory(saved,previous[q+int2(0,-1)]) || !sameHistory(saved,previous[q+int2(0,1)])) return base;

    float confidence = min(hit.z,last.z) * (1.f-smoothstep(.55f*limit,limit,error));
    float2 candidate = lerp(base,reflected,confidence);
    // A partial blend must also land on the same receiver as the reflected
    // ray. Never interpolate across silhouettes into the previous foreground.
    float2 target = oldRaster+candidate;
    if (any(target < 1.f) || any(target >= size-1.f)) return base;
    int2 cell=int2(target);
    [branch] if (any(cell!=q)) {
        int2 delta=abs(cell-q);
        if (any(delta>2)) return base;
        if (!sameHistory(saved,previous[cell]) || !sameHistory(saved,previous[cell+int2(-1,0)]) ||
            !sameHistory(saved,previous[cell+int2(1,0)]) || !sameHistory(saved,previous[cell+int2(0,-1)]) ||
            !sameHistory(saved,previous[cell+int2(0,1)])) return base;
        // Two diagonal steps are the only accepted span for which both
        // endpoint crosses miss a cell between them.
        [branch] if (all(delta==2) && !sameHistory(saved,previous[(q+cell)>>1])) return base;
    }
    return rounded(candidate);
}

[numthreads(8,8,1)]
void main(uint2 p : SV_DispatchThreadID) {
    if (any(p >= uint2(raster.xy))) return;
    float4 hit = witness[p];
    float w = 0.f;
    uint record = 0u;
    [branch] if (valid(hit)) {
        // Validate against the real, wall-corrected DLSS depth on BOTH
        // frames, including a seed frame on which no MV is generated.
        if (onReceiver(hit.x,int2(p),w)) record = packHistory(hit);
    }
    [branch] if (shift.w > 0.f || (shift.w < 0.f && record != 0u)) {
        float2 base = inputMV[p];
        [branch] if (record != 0u) base = resolve(p,base,hit,w,record);
        if (shift.w > 0.f) outputMV[p] = base;
    }
    validated[p] = record;
}
)hlsl";
}
