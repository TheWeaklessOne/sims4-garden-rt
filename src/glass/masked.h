#pragma once
#include "resources.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include "../alpha/foliage.h"

namespace ts4glass {
inline bool createLeaf(ID3D11Device* dev, unsigned kind, ID3D11GeometryShader** gs) noexcept {
    if (!dev || !gs || kind<16 || kind>=20) return false;
    const auto& code=compiled::masked[kind-16];
    D3D11_SO_DECLARATION_ENTRY desc={0,"SV_Position",0,0,4,0};
    UINT stride=16;
    return SUCCEEDED(dev->CreateGeometryShaderWithStreamOutput(
        code.bytes,code.size,&desc,1,&stride,1,D3D11_SO_NO_RASTERIZED_STREAM,nullptr,gs));
}

// LeafBindings releases just GS t0/s0/b0 after a successful replay.
inline bool bind(ID3D11DeviceContext* ctx, unsigned kind) noexcept {
    using namespace detail;
    if (!ctx || kind<16 || kind>=20) return false;
    ComPtr<ID3D11ShaderResourceView> map;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Buffer> cb;
    ctx->GSGetShaderResources(0,1,&map);
    ctx->GSGetSamplers(0,1,&sampler);
    ctx->GSGetConstantBuffers(0,1,&cb);
    Sample diffuse; SourceCB source;
    if (map || sampler || cb || !diffuse.get(ctx,kind<18?3:6,kind<18?2:6) ||
        !source.get(ctx,compiled::masked[kind-16].rows)) {
        ++frames.missing;
        return false;
    }
    ctx->GSSetShaderResources(0,1,diffuse.map.GetAddressOf());
    ctx->GSSetSamplers(0,1,diffuse.sampler.GetAddressOf());
    if (source.extended && (source.first || source.count<4096))
        source.extended->GSSetConstantBuffers1(0,1,source.buffer.GetAddressOf(),&source.first,&source.count);
    else ctx->GSSetConstantBuffers(0,1,source.buffer.GetAddressOf());
    ++frames.recorded[kind-16];
    return true;
}

namespace detail {
inline bool appendGrid(const float* xyz, const unsigned* bits, std::vector<float>& dest, size_t limit) {
    if ((bits[0]&bits[1]&bits[2]&bits[3])==65535u)
        return ts4alpha::foliage(xyz,65535u,dest,limit);
    const auto first=dest.size();
    float v[18]; std::copy_n(xyz,9,v);
    for (unsigned i=0;i<9;++i) v[i+9]=float((double(xyz[i])+xyz[(i+3)%9])*.5);
    // A, B, C, AB, BC, CA. Order and winding follow masked.hlsl.
    constexpr unsigned tile[][3]={{0,3,5},{3,1,4},{5,4,2},{3,4,5}};
    for (unsigned i=0;i<4;i++) if (bits[i]) {
        float part[9];
        for (unsigned j=0;j<3;++j) std::copy_n(v+3*tile[i][j],3,part+3*j);
        if (!ts4alpha::foliage(part,bits[i],dest,limit-(dest.size()-first)/9)) {
            dest.resize(first);
            return false;
        }
    }
    return true;
}
} // namespace detail

// The caller passes the existing static-geometry budget. A malformed stream
// or overflow drops the complete draw, never an opaque replacement.
template<class Snapshot, class Inverse>
inline bool decode(Snapshot& out, const Inverse& inv, const float* src, unsigned n, unsigned budget) {
    auto& stats=out.stats;
    auto& dst=out.statics;
    const size_t base=dst.size();
    auto fail=[&] { dst.resize(base); ++detail::frames.rejected; return false; };
    if (!src || !n || n%3 || n>3u*16384u || base%9 || stats.maskedKept>=budget) return fail();
    unsigned partial=0;
    for (unsigned i=0;i<n;i+=3,src+=12) {
        unsigned fragment[3];
        float xyz[9];
        for (unsigned k=0;k<3;++k) {
            const float q=src[k*4+2];
            if (!(q>=0 && q<=(k==2?65535.f:16777215.f)) || float(unsigned(q))!=q ||
                !inv.vertex(src+k*4,false,xyz+k*3,stats)) {
                ++stats.invalid; return fail();
            }
            fragment[k]=unsigned(q);
        }
        if (!(fragment[0]|fragment[1]|fragment[2])) { ++stats.invalid; return fail(); }
        float d2=0;
        for (unsigned k=0;k<3;++k) {
            const float lo=(std::min)({xyz[k],xyz[k+3],xyz[k+6]});
            const float hi=(std::max)({xyz[k],xyz[k+3],xyz[k+6]});
            const float d=(std::max)({0.f,lo-inv.cam[k],inv.cam[k]-hi});
            d2+=d*d;
        }
        if (d2>28.f*28.f) continue;
        const unsigned bits[]={fragment[0]&65535u,(fragment[0]>>16)|((fragment[1]&255u)<<8),
                               fragment[1]>>8,fragment[2]};
        const auto remaining=budget-stats.maskedKept-(dst.size()-base)/9;
        if (!detail::appendGrid(xyz,bits,dst,remaining)) return fail();
        partial+=(bits[0]&bits[1]&bits[2]&bits[3])!=65535u;
    }
    const unsigned added=unsigned((dst.size()-base)/9);
    stats.maskedCut+=partial; stats.maskedKept+=added; stats.maskedHit+=n/3;
    ++stats.captured; stats.vertices+=n;
    ++detail::frames.resolved;
    detail::frames.cut+=partial;
    detail::frames.triangles+=added;
    return true;
}
} // namespace ts4glass
