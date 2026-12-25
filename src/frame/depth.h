#pragma once

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <vector>

// Render-thread only. The caller supplies an isolated context state with the
// game's DSV unbound and restores the game state after consuming the SRV.
struct TS4Depth {
    void clear() { *this = TS4Depth{}; }

    // Borrowed raw device depth. Reused (overwritten) per resolution until
    // clear() or a device change. Call clear() on swap-chain resize/teardown.
    ID3D11ShaderResourceView* resolve(ID3D11DeviceContext* ctx,
                                     ID3D11DepthStencilView* dsv, bool reversed) {
        if (!ctx || !dsv) return nullptr;

        D3D11_DEPTH_STENCIL_VIEW_DESC view{};
        dsv->GetDesc(&view);
        UINT mip = 0, slice = 0;
        switch (view.ViewDimension) {
        case D3D11_DSV_DIMENSION_TEXTURE2D:
            mip = view.Texture2D.MipSlice;
            break;
        case D3D11_DSV_DIMENSION_TEXTURE2DMS:
            break;
        case D3D11_DSV_DIMENSION_TEXTURE2DARRAY:
            if (view.Texture2DArray.ArraySize != 1) return nullptr;
            mip = view.Texture2DArray.MipSlice;
            slice = view.Texture2DArray.FirstArraySlice;
            break;
        case D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY:
            if (view.Texture2DMSArray.ArraySize != 1) return nullptr;
            slice = view.Texture2DMSArray.FirstArraySlice;
            break;
        default: return nullptr;
        }

        DXGI_FORMAT storage, readable;
        switch (view.Format) {
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
            storage = DXGI_FORMAT_R24G8_TYPELESS;
            readable = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            break;
        case DXGI_FORMAT_D32_FLOAT:
            storage = DXGI_FORMAT_R32_TYPELESS;
            readable = DXGI_FORMAT_R32_FLOAT;
            break;
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
            storage = DXGI_FORMAT_R32G8X24_TYPELESS;
            readable = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            break;
        case DXGI_FORMAT_D16_UNORM:
            storage = DXGI_FORMAT_R16_TYPELESS;
            readable = DXGI_FORMAT_R16_UNORM;
            break;
        default: return nullptr;
        }

        Ptr<ID3D11Resource> resource;
        Ptr<ID3D11Texture2D> source;
        dsv->GetResource(&resource);
        if (!resource || FAILED(resource.As(&source))) return nullptr;
        D3D11_TEXTURE2D_DESC desc{};
        source->GetDesc(&desc);
        const UINT width = (desc.Width >> mip) ? (desc.Width >> mip) : 1;
        const UINT height = (desc.Height >> mip) ? (desc.Height >> mip) : 1;
        const bool msaa = desc.SampleDesc.Count > 1;

        Ptr<ID3D11Device> device;
        ctx->GetDevice(&device);
        if (!device || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return nullptr;
        if (device.Get() != device_.Get()) {
            clear();
            device_ = device;
        }

        auto* cs = shader(msaa, reversed);
        if (!cs || !prepareCopy(width, height, desc.SampleDesc, storage, readable)) return nullptr;
        auto* out = output(width, height);
        if (!out) return nullptr;

        // Copy the entire selected subresource. A typed game DSV texture may
        // have no SRV bind flag and cannot be sampled directly.
        ctx->CopySubresourceRegion(copy_.Get(), 0, 0, 0, 0, source.Get(),
                                   D3D11CalcSubresource(mip, slice, desc.MipLevels), nullptr);
        ctx->CSSetShader(cs, nullptr, 0);
        ctx->CSSetShaderResources(0, 1, input_.GetAddressOf());
        ctx->CSSetUnorderedAccessViews(0, 1, out->uav.GetAddressOf(), nullptr);
        ctx->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        ID3D11UnorderedAccessView* noUav = nullptr;
        ID3D11ShaderResourceView* noSrv = nullptr;
        ctx->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
        ctx->CSSetShaderResources(0, 1, &noSrv);
        ctx->CSSetShader(nullptr, nullptr, 0);
        return out->srv.Get();
    }

private:
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    struct Output {
        UINT width, height;
        Ptr<ID3D11ShaderResourceView> srv;
        Ptr<ID3D11UnorderedAccessView> uav;
    };
    Ptr<ID3D11Device> device_;
    Ptr<ID3D11ComputeShader> shaders_[3];
    Ptr<ID3D11Texture2D> copy_;
    Ptr<ID3D11ShaderResourceView> input_;
    std::vector<Output> outputs_;

    bool prepareCopy(UINT width, UINT height, DXGI_SAMPLE_DESC samples,
                     DXGI_FORMAT storage, DXGI_FORMAT readable) {
        D3D11_TEXTURE2D_DESC d{};
        if (copy_) {
            copy_->GetDesc(&d);
            if (d.Width == width && d.Height == height && d.Format == storage &&
                d.SampleDesc.Count == samples.Count && d.SampleDesc.Quality == samples.Quality)
                return true;
            input_.Reset();
            copy_.Reset();
        }
        d.Width = width;
        d.Height = height;
        d.MipLevels = d.ArraySize = 1;
        d.Format = storage;
        d.SampleDesc = samples;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        Ptr<ID3D11Texture2D> texture;
        if (FAILED(device_->CreateTexture2D(&d, nullptr, &texture))) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = readable;
        if (samples.Count > 1) {
            v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        } else {
            v.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            v.Texture2D.MipLevels = 1;
        }
        if (FAILED(device_->CreateShaderResourceView(texture.Get(), &v, &input_))) return false;
        copy_ = texture;
        return true;
    }

    Output* output(UINT width, UINT height) {
        for (auto& o : outputs_)
            if (o.width == width && o.height == height) return &o;
        D3D11_TEXTURE2D_DESC d{};
        d.Width = width;
        d.Height = height;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_R32_FLOAT;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        Ptr<ID3D11Texture2D> texture;
        Output o{width, height, {}, {}};
        if (FAILED(device_->CreateTexture2D(&d, nullptr, &texture)) ||
            FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &o.srv)) ||
            FAILED(device_->CreateUnorderedAccessView(texture.Get(), nullptr, &o.uav)))
            return nullptr;
        outputs_.push_back(o);
        return &outputs_.back();
    }

    ID3D11ComputeShader* shader(bool msaa, bool reversed) {
        auto& cs = shaders_[msaa ? (reversed ? 2 : 1) : 0];
        if (cs) return cs.Get();
        static constexpr char code[] = R"(
#if MSAA
Texture2DMS<float> src : register(t0);
#else
Texture2D<float> src : register(t0);
#endif
RWTexture2D<float> dst : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w, h, count;
#if MSAA
    src.GetDimensions(w, h, count);
#else
    src.GetDimensions(w, h);
#endif
    if (id.x >= w || id.y >= h) return;
#if MSAA
    float z = src.Load(id.xy, 0);
    for (uint i = 1; i < count; ++i)
        z = NEAREST(z, src.Load(id.xy, i));
    dst[id.xy] = z;
#else
    dst[id.xy] = src.Load(int3(id.xy, 0));
#endif
}
)";
        const D3D_SHADER_MACRO defs[] = {
            {"MSAA", msaa ? "1" : "0"}, {"NEAREST", reversed ? "max" : "min"}, {nullptr, nullptr}
        };
        Ptr<ID3DBlob> blob;
        if (FAILED(D3DCompile(code, sizeof(code) - 1, "ts4-depth", defs, nullptr, "main",
                              "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, nullptr)) ||
            FAILED(device_->CreateComputeShader(blob->GetBufferPointer(), blob->GetBufferSize(),
                                                nullptr, &cs))) return nullptr;
        return cs.Get();
    }
};
