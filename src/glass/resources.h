#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include "programs.h"
#include "bytecode.h"

namespace ts4glass::detail {
using Microsoft::WRL::ComPtr;
struct Sample {
    ComPtr<ID3D11ShaderResourceView> map;
    ComPtr<ID3D11SamplerState> sampler;
    bool matches(UINT size,DXGI_FORMAT format) const noexcept {
        if (!map) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC view{}; map->GetDesc(&view);
        if (view.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D ||
            view.Texture2D.MostDetailedMip || view.Format!=format) return false;
        ComPtr<ID3D11Resource> r; map->GetResource(&r);
        ComPtr<ID3D11Texture2D> t;
        if (!r || FAILED(r.As(&t))) return false;
        D3D11_TEXTURE2D_DESC desc{}; t->GetDesc(&desc);
        return desc.Width==size && desc.Height==size && desc.SampleDesc.Count==1;
    }
    bool get(ID3D11DeviceContext* ctx, UINT slot, UINT s) noexcept {
        ctx->PSGetShaderResources(slot,1,&map);
        ctx->PSGetSamplers(s,1,&sampler);
        if (!map || !sampler) return false;
        D3D11_SAMPLER_DESC state{}; sampler->GetDesc(&state);
        if (D3D11_DECODE_IS_COMPARISON_FILTER(state.Filter)) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC d{}; map->GetDesc(&d);
        if (d.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) return false;
        switch (d.Format) {
        case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return true;
        default: return false;
        }
    }
};

struct SourceCB {
    ComPtr<ID3D11DeviceContext1> extended;
    ComPtr<ID3D11Buffer> buffer;
    UINT first=0, count=0;
    bool get(ID3D11DeviceContext* ctx, unsigned rows) noexcept {
        if (!rows) return true;
        if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&extended))))
            extended->PSGetConstantBuffers1(0,1,&buffer,&first,&count);
        else ctx->PSGetConstantBuffers(0,1,&buffer);
        if (!buffer || (extended && count<rows)) return false;
        D3D11_BUFFER_DESC b{}; buffer->GetDesc(&b);
        return first<=b.ByteWidth/16 && rows<=b.ByteWidth/16-first;
    }
};

// One increment per draw or decoded packet. No per-triangle synchronization.
struct FrameCounts {
    std::atomic_uint64_t recorded[4]{}, missing{}, resolved{}, cut{}, triangles{}, rejected{};
    void clear() noexcept {
        for (auto& i:recorded) i=0;
        missing=0; resolved=0; cut=0; triangles=0; rejected=0;
    }
};
inline FrameCounts frames;
} // namespace ts4glass::detail
