#pragma once

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cmath>

// Run in a clean, isolated D3D11 context state. The caller restores game
// state and guards its draw hooks. Never hold a reference to a swap buffer.
struct TS4Compositor {
    float sharpen = 0.0f; // 0..1, applied to the processed scene only.

    void clear() {
        const float amount = sharpen;
        *this = TS4Compositor{};
        sharpen = amount;
    }

    bool merge(ID3D11DeviceContext* ctx, ID3D11Texture2D* original,
               ID3D11Texture2D* processed, ID3D11Texture2D* final) {
        if (!ctx || !original || !processed || !final ||
            original == processed || original == final || processed == final)
            return false;

        ID3D11Texture2D* src[] = {original, processed, final};
        D3D11_TEXTURE2D_DESC desc[3]{};
        DXGI_FORMAT formats[3]{};
        for (UINT i = 0; i < 3; ++i) {
            src[i]->GetDesc(&desc[i]);
            const auto& d = desc[i];
            formats[i] = unorm(d.Format);
            if (formats[i] == DXGI_FORMAT_UNKNOWN || d.Width != desc[0].Width ||
                d.Height != desc[0].Height || d.SampleDesc.Count != 1 ||
                d.SampleDesc.Quality != 0 || d.ArraySize != 1 || d.MipLevels != 1)
                return false;
        }
        if (desc[2].Usage != D3D11_USAGE_DEFAULT) return false;

        Ptr<ID3D11Device> device;
        ctx->GetDevice(&device);
        if (!device || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return false;
        if (device.Get() != device_.Get()) {
            clear();
            device_ = device;
        }
        const UINT w = desc[0].Width, h = desc[0].Height;
        if (!pipeline() || !textures(w, h, formats)) return false;

        // Compare resource owners, since a context can expose a device proxy.
        Ptr<ID3D11Device> owner;
        result_->GetDevice(&owner);
        for (auto* tex : src) {
            Ptr<ID3D11Device> other;
            tex->GetDevice(&other);
            if (other.Get() != owner.Get()) return false;
        }

        const float amount = !std::isfinite(sharpen) || sharpen < 0.f ? 0.f :
                             sharpen > 1.f ? 1.f : sharpen;
        if (amount != applied_) {
            const float data[4] = {amount, 0, 0, 0};
            ctx->UpdateSubresource(settings_.Get(), 0, nullptr, data, 0, 0);
            applied_ = amount;
        }
        // All inputs may be RTV-only. Snapshot them before drawing and only
        // commit a complete result, including when BGRA UAVs are unavailable.
        for (UINT i = 0; i < 3; ++i) ctx->CopyResource(copies_[i].Get(), src[i]);
        D3D11_VIEWPORT viewport{0, 0, float(w), float(h), 0, 1};
        ctx->RSSetViewports(1, &viewport);
        ctx->RSSetState(nullptr);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs_.Get(), nullptr, 0);
        ctx->GSSetShader(nullptr, nullptr, 0);
        ctx->HSSetShader(nullptr, nullptr, 0);
        ctx->DSSetShader(nullptr, nullptr, 0);
        ctx->PSSetShader(ps_.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, settings_.GetAddressOf());
        ID3D11ShaderResourceView* inputs[] = {views_[0].Get(), views_[1].Get(), views_[2].Get()};
        ctx->PSSetShaderResources(0, 3, inputs);
        ctx->OMSetBlendState(nullptr, nullptr, ~0u);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
        ctx->Draw(3, 0);

        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView* empty[3]{};
        ctx->PSSetShaderResources(0, 3, empty);
        ctx->CopyResource(final, result_.Get());
        return true;
    }

private:
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11Device> device_;
    Ptr<ID3D11VertexShader> vs_;
    Ptr<ID3D11PixelShader> ps_;
    Ptr<ID3D11Buffer> settings_;
    float applied_ = -1.f;
    Ptr<ID3D11Texture2D> copies_[3], result_;
    Ptr<ID3D11ShaderResourceView> views_[3];
    Ptr<ID3D11RenderTargetView> rtv_;
    UINT width_ = 0, height_ = 0;
    DXGI_FORMAT formats_[3]{};

    static DXGI_FORMAT unorm(DXGI_FORMAT f) {
        switch (f) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        default: return DXGI_FORMAT_UNKNOWN;
        }
    }

    bool textures(UINT w, UINT h, const DXGI_FORMAT* formats) {
        if (rtv_ && width_ == w && height_ == h &&
            formats_[0] == formats[0] && formats_[1] == formats[1] && formats_[2] == formats[2])
            return true;
        rtv_.Reset();
        result_.Reset();
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        for (UINT i = 0; i < 3; ++i) {
            d.Format = formats_[i] = formats[i];
            views_[i].Reset();
            copies_[i].Reset();
            if (FAILED(device_->CreateTexture2D(&d, nullptr, &copies_[i])) ||
                FAILED(device_->CreateShaderResourceView(copies_[i].Get(), nullptr, &views_[i])))
                return false;
        }
        d.Format = formats[2];
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device_->CreateTexture2D(&d, nullptr, &result_)) ||
            FAILED(device_->CreateRenderTargetView(result_.Get(), nullptr, &rtv_)))
            return false;
        width_ = w;
        height_ = h;
        return true;
    }

    bool pipeline() {
        if (settings_) return true;
        static constexpr char code[] = R"(
Texture2D<float4> before : register(t0);
Texture2D<float4> fx : register(t1);
Texture2D<float4> nativeFrame : register(t2);
cbuffer Options : register(b0) { float sharpen; };

float4 fullscreenVS(uint id : SV_VertexID) : SV_Position {
    float2 xy = float2((id << 1) & 2, id & 2);
    return float4(xy * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 merge(float4 pos : SV_Position) : SV_Target {
    int2 p = int2(pos.xy);
    float4 game = nativeFrame[p];
    // Even a single changed RGB code is part of the HUD, including its
    // translucent edges. Alpha may change independently on the swap chain.
    if (any(game.rgb != before[p].rgb)) return game;

    float3 c = fx[p].rgb;
    float3 sum = 0, lo = c, hi = c;
    float feather = 0;
    const int2 offsets[4] = {int2(-1,0), int2(1,0), int2(0,-1), int2(0,1)};
    uint w, h;
    fx.GetDimensions(w, h);
    [unroll] for (int i = 0; i < 4; ++i) {
        int2 q = clamp(p + offsets[i], int2(0,0), int2(w,h) - 1);
        feather += any(nativeFrame[q].rgb != before[q].rgb) ? 0.125 : 0;
        [branch] if (sharpen > 0) {
            float3 neighbor = fx[q].rgb;
            sum += neighbor;
            lo = min(lo, neighbor);
            hi = max(hi, neighbor);
        }
    }
    // Limit sharpening to the local scene range to suppress ringing.
    c = clamp(c + sharpen * (c - sum * 0.25), lo, hi);
    return float4(lerp(c, game.rgb, feather), game.a);
}
)";
        Ptr<ID3DBlob> vertex, pixel;
        constexpr UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
        if (FAILED(D3DCompile(code, sizeof(code)-1, "ts4-composite", nullptr, nullptr,
                              "fullscreenVS", "vs_5_0", flags, 0, &vertex, nullptr)) ||
            FAILED(D3DCompile(code, sizeof(code)-1, "ts4-composite", nullptr, nullptr,
                              "merge", "ps_5_0", flags, 0, &pixel, nullptr))) return false;
        if (FAILED(device_->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(),
                                                nullptr, &vs_)) ||
            FAILED(device_->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(),
                                               nullptr, &ps_))) return false;
        D3D11_BUFFER_DESC b{};
        b.ByteWidth = 16;
        b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(device_->CreateBuffer(&b, nullptr, &settings_));
    }
};
