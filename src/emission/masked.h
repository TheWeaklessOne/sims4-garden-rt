#pragma once
#include "programs.h"
#include "../glass/masked.h"

namespace ts4emit {
// InstancedScrollingLight shares output packing, alpha threshold location
// and UVs with InstancedWindow #17. Its diffuse texture is t2/s1.
inline bool createLeaf(ID3D11Device* dev,ID3D11GeometryShader** gs) noexcept {
    return enabled && ts4glass::createLeaf(dev,17,gs);
}
inline bool bind(ID3D11DeviceContext* ctx) noexcept {
    if(!enabled || !ctx)return false;
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11ShaderResourceView> map;
    ComPtr<ID3D11SamplerState> sample;
    ComPtr<ID3D11Buffer> cb;
    ctx->GSGetShaderResources(0,1,&map);
    ctx->GSGetSamplers(0,1,&sample);
    ctx->GSGetConstantBuffers(0,1,&cb);
    ts4glass::detail::Sample diffuse;
    ts4glass::detail::SourceCB source;
    if(map || sample || cb || !diffuse.get(ctx,2,1) || !source.get(ctx,12))return false;
    ctx->GSSetShaderResources(0,1,diffuse.map.GetAddressOf());
    ctx->GSSetSamplers(0,1,diffuse.sampler.GetAddressOf());
    if(source.extended && (source.first || source.count<4096))
        source.extended->GSSetConstantBuffers1(0,1,source.buffer.GetAddressOf(),&source.first,&source.count);
    else ctx->GSSetConstantBuffers(0,1,source.buffer.GetAddressOf());
    return true;
}
}
