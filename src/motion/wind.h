#pragma once

// Motion of trees, plants and grass in the wind, for the exact shader pairs of
// the game. The shader finds the previous transform of the same plant itself.
#include "motion.h"
#include "wind_table.h"
#include <algorithm>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

namespace ts4motion::detail {
inline constexpr int windLayouts=11;
inline constexpr bool grassLayout(int type){return (type>=2 && type<=4) || type>=9;}
inline constexpr bool seasonGate(int type){return type==7 || type==8 || type==10;}
// All plants of the packs with proven motion. The switches below are the pairs
// measured in the game first.
inline const WindProgram* windProgram(UINT vs){
    const auto* p=std::lower_bound(std::begin(windPrograms),std::end(windPrograms),vs,
        [](const WindProgram& a,UINT key){return a.vs<key;});
    if(p!=std::end(windPrograms) && p->vs==vs)return p;
    return nullptr;
}
inline bool windPair(UINT vs,UINT ps) {
    if(const auto* p=windProgram(vs))return std::binary_search(windPixels+p->begin,windPixels+p->end,ps);
    switch(vs){
    // Exact snow variants. Two of the dual-UV layouts conditionally hide
    // vertices based on season; only GPU history contains that threshold.
    case 0x4583067f:return ps==0x5d062176;
    case 0xfd1231df:return ps==0x1044f504 || ps==0x4c235627;
    case 0x9a55fea6:return ps==0x57018552;
    case 0x7cf652af:return ps==0x467bc591;
    case 0xed0376e9:return ps==0xf149a11e;
    case 0xa5835dc3:return ps==0x2719df83 || ps==0x47f54110;
    case 0xf17363be:return ps==0xafb68498;
    case 0xe6592d56:return ps==0xb4bfc811;
    case 0xda87f255:return ps==0x45eecc23;
    case 0x0fd5ef02:return ps==0x099e9768 || ps==0x765c87f4;
    case 0xf072dfe5:return ps==0xb12a781e || ps==0xceecf24f;
    case 0x2478f985:return ps==0x5d9d1c6a || ps==0xa705fbf9;
    case 0xfe1db840:return ps==0x400b1740 || ps==0x689b197b;
    case 0xe9d9d6b4:return ps==0xa89feb2d || ps==0x2ac6ad60;
    default:return false;
    }
}
inline int windVariant(UINT vs){
    if(const auto* p=windProgram(vs))return p->type;
    switch(vs){
    case 0x4583067f:case 0xfd1231df:return 0;
    case 0x9a55fea6:return 2;
    case 0x7cf652af:return 3;
    case 0xed0376e9:return 4;
    case 0xa5835dc3:return 5;
    case 0xf17363be:return 6;
    case 0xe6592d56:return 7;
    case 0xda87f255:return 8;
    case 0x0fd5ef02:return 0; // tree with tangent, COLOR1 in v12
    case 0xf072dfe5:return 1; // tree without tangent, COLOR1 in v11
    case 0x2478f985:return 2; // grass with vertex color
    case 0xfe1db840:return 3; // grass
    case 0xe9d9d6b4:return 4; // grass with tangent
    default:return -1;
    }
}

inline constexpr char windShader[]=R"(
#define BENDS (TYPE < 2 || (TYPE >= 5 && TYPE <= 8))
#define GATED (TYPE == 7 || TYPE == 8 || TYPE == 10)
cbuffer Geometry : register(b0) { float4 scale, uvScale, wave; }
cbuffer Scale : register(b1) { float4 decode; }
cbuffer Camera : register(b2) { float4 eye, absoluteRows[4], m[4]; }
#if GATED
cbuffer Weather : register(b3) { float4 season[4]; }
#endif
cbuffer Jitter : register(b12) { float4 jitter; }
struct Input {
    float4 position:POSITION;
    float4 normal:NORMAL;
    float4 origin:POSITION1;
    float4 spin:POSITION2;
    float4 x3:POSITION3;
#if TYPE >= 9
    float4 x5:POSITION5;
    float4 x6:POSITION6;
    float3 x7:POSITION7;
    float4 x8:POSITION8;
#else
    float4 x4:POSITION4;
    float4 x5:POSITION5;
    float3 x6:POSITION6;
    float3 x7:POSITION7;
#endif
    float2 uv:TEXCOORD;
#if (TYPE >= 5 && TYPE <= 8) || TYPE == 10
    float2 seasonUV:TEXCOORD1;
#endif
#if TYPE == 2 || BENDS
    float4 tint:COLOR0;
#endif
#if TYPE == 0 || TYPE == 4 || TYPE == 5 || TYPE == 7
    float4 tangent:TANGENT;
#endif
#if BENDS
    float4 bend:COLOR1;
#endif
};
struct Output {
    float4 pos:SV_POSITION;
    float4 now:TEXCOORD0;
    float4 prev:TEXCOORD1;
};

float4 relative(Input i, float3 e, float3 amplitude) {
    float3 q,center;
#if BENDS
    float3 off=(i.bend.xyz-.5)*amplitude.z;
    off*=mad(i.bend.w,amplitude.y-amplitude.x,amplitude.x);
    float3 local=float3(dot(off.xz,i.spin.xz),off.y,dot(off.xz,float2(-i.spin.z,i.spin.x)));
    q=mad(i.position.xyz,decode.x,local/scale.x)*scale.x;
    center=i.origin.xyz;
#else
    q=(i.position.xyz*decode.x)*scale.x;
    center=mad(amplitude,q.y,i.origin.xyz);
#endif
    float2 v=q.xz*i.origin.w;
    float3 r=center-e;
    r.x+=dot(v,float2(i.spin.x,-i.spin.z));
    r.z+=dot(v.yx,i.spin.xz);
    r.y=mad(q.y,i.origin.w,r.y);
    return float4(r,1.);
}
Output vsMain(Input i) {
    Output o=(Output)0;
#if GATED
    precise float branchUV=(i.seasonUV.x*decode.w)*uvScale.z;
    if (branchUV<season[3].w) { o.pos=float4(0,0,-10000,1); return o; }
#endif
    uint off=pickWind(scale,uvScale,wave.xyz);
    if(!off){ o.pos=float4(0,0,-1,1); return o; }
    if (oldRows[off+5].x!=decode.x) { o.pos=float4(0,0,-1,1); return o; }
#if GATED
    // Newly exposed or disappearing cards have no reliable prior sample.
    if (oldRows[off+4].w!=season[3].w || oldRows[off+5].w!=decode.w) { o.pos=float4(0,0,-1,1); return o; }
#endif
    float4 a=relative(i,eye.xyz,wave.xyz);
    float4 b=relative(i,oldRows[off+3].xyz,oldRows[off+2].xyz);
    o.prev=float4(dot(b,oldRows[off+8]),dot(b,oldRows[off+9]),dot(b,oldRows[off+10]),dot(b,oldRows[off+11]));
    o.now=float4(dot(a,m[0]),dot(a,m[1]),dot(a,m[2]),dot(a,m[3]));
    o.pos=o.now;
    o.pos.xy+=jitter.xy*o.pos.w;
    return o;
}
float4 psMain(Output o):SV_Target {
    if(o.prev.w<=1e-5 || o.now.w<=1e-5)discard;
    float2 delta=o.prev.xy/o.prev.w-o.now.xy/o.now.w;
    float z=min(o.pos.z,1.-1./16777216.)*2048.;
    // Positive tag above one distinguishes vegetation from both skin formats.
    return float4(delta,frac(z),1.+floor(z));
}
)";
} // ts4motion::detail
