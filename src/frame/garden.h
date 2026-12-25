#pragma once

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include "camera.h"

// Scene pass in an isolated immediate context. No history or random samples.
// strength 1.0 is the default effect. Pass 0 for a no-op.
struct TS4Garden {
    void clear() { *this = TS4Garden{}; }

    bool apply(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depth,
               ID3D11Texture2D* color, const float* cam, float strength = 1.0f) {
        if (!ctx || !depth || !color || !std::isfinite(strength) || !ts4_valid(cam))
            return false;
        if (strength <= 0) return true;
        D3D11_TEXTURE2D_DESC c{}, z{};
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        depth->GetDesc(&view);
        if (view.Format != DXGI_FORMAT_R32_FLOAT ||
            view.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D ||
            view.Texture2D.MostDetailedMip != 0) return false;
        Ptr<ID3D11Resource> res;
        Ptr<ID3D11Texture2D> tex;
        depth->GetResource(&res);
        if (!res || FAILED(res.As(&tex))) return false;
        tex->GetDesc(&z);
        color->GetDesc(&c);
        if (std::abs(double(z.Width)*c.Height-double(z.Height)*c.Width) > (c.Width+c.Height)*.5 || c.ArraySize != 1 ||
            c.MipLevels != 1 || c.SampleDesc.Count != 1 || c.SampleDesc.Quality != 0 ||
            c.Usage != D3D11_USAGE_DEFAULT) return false;
        if (c.Format == DXGI_FORMAT_R8G8B8A8_TYPELESS) c.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (c.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS) c.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        if (c.Format != DXGI_FORMAT_R8G8B8A8_UNORM && c.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
            return false;

        // LocalToClip rows z,w have parallel xyz. Therefore z/w = A + B/w,
        // including reversed Z. Clip w is camera-forward distance in TS4 units.
        const float* m = cam + 20;
        auto dot3 = [m](int i, int j) {
            double d = 0;
            for (int k = 0; k < 3; ++k) d += double(m[i+k])*m[j+k];
            return d;
        };
        const double a = dot3(8,12) / dot3(12,12);
        const double b = m[11] - a*m[15];
        if (std::abs(b) < 1e-6 || (b < 0 ? a < 0.99999 : a > 0.00001)) return false;
        const float data[8] = {
            float(a), float(b), float(2 / (std::sqrt(dot3(0,0))*c.Width)),
            float(2 / (std::sqrt(dot3(4,4))*c.Height)),
            float(z.Width)/c.Width, float(z.Height)/c.Height,
            strength > 1.4f ? 1.4f : strength, 0
        };

        Ptr<ID3D11Device> device;
        ctx->GetDevice(&device);
        if (!device || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return false;
        if (device.Get() != device_.Get()) {
            clear();
            device_ = device;
        }
        if (!pipeline() || !textures(c.Width, c.Height, c.Format)) return false;
        Ptr<ID3D11Device> owner, colorOwner, depthOwner;
        result_->GetDevice(&owner);
        color->GetDevice(&colorOwner);
        tex->GetDevice(&depthOwner);
        if (owner.Get()!=colorOwner.Get() || owner.Get()!=depthOwner.Get()) return false;
        ctx->UpdateSubresource(params_.Get(), 0, nullptr, data, 0, 0);
        ctx->CopyResource(input_.Get(), color);
        const D3D11_VIEWPORT viewport{0, 0, float(c.Width), float(c.Height), 0, 1};
        ctx->RSSetViewports(1, &viewport);
        ctx->RSSetState(nullptr);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs_.Get(), nullptr, 0);
        ctx->HSSetShader(nullptr, nullptr, 0);
        ctx->DSSetShader(nullptr, nullptr, 0);
        ctx->GSSetShader(nullptr, nullptr, 0);
        ctx->PSSetShader(ps_.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, params_.GetAddressOf());
        ID3D11ShaderResourceView* views[] = {srv_.Get(), depth};
        ctx->PSSetShaderResources(0, 2, views);
        ctx->OMSetBlendState(nullptr, nullptr, ~0u);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView* empty[2]{};
        ctx->PSSetShaderResources(0, 2, empty);
        ctx->CopyResource(color, result_.Get());
        return true;
    }

private:
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11Device> device_;
    Ptr<ID3D11VertexShader> vs_;
    Ptr<ID3D11PixelShader> ps_;
    Ptr<ID3D11Buffer> params_;
    Ptr<ID3D11Texture2D> input_, result_;
    Ptr<ID3D11ShaderResourceView> srv_;
    Ptr<ID3D11RenderTargetView> rtv_;

    bool textures(UINT w, UINT h, DXGI_FORMAT format) {
        D3D11_TEXTURE2D_DESC d{};
        if (rtv_) {
            result_->GetDesc(&d);
            if (d.Width == w && d.Height == h && d.Format == format) return true;
        }
        rtv_.Reset();
        d.Width = w;
        d.Height = h;
        d.ArraySize = d.MipLevels = d.SampleDesc.Count = 1;
        d.Format = format;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device_->CreateTexture2D(&d, nullptr, &input_)) ||
            FAILED(device_->CreateShaderResourceView(input_.Get(), nullptr, &srv_))) return false;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        return SUCCEEDED(device_->CreateTexture2D(&d, nullptr, &result_)) &&
               SUCCEEDED(device_->CreateRenderTargetView(result_.Get(), nullptr, &rtv_));
    }

    bool pipeline() {
        if (params_) return true;
        static constexpr char shader[] = R"(
Texture2D<float4> scene : register(t0);
Texture2D<float> depth : register(t1);
cbuffer Camera : register(b0) {
    float A, B; float2 pixelSize;
    float2 scale; float strength;
};
float4 vs(uint id : SV_VertexID) : SV_Position {
    float2 v = float2((id << 1) & 2, id & 2);
    return float4(v * float2(2,-2) + float2(-1,1), 0, 1);
}

// Symmetric horizon slices. Depth is affine in screen coordinates on a
// plane, so opposite signed horizons cancel even for a steeply tilted wall.
// Fixed radii in output pixels, with a second, physical falloff in view space.
static const int2 taps[16] = {
    int2(1,0), int2(0,1), int2(2,2), int2(2,-2),
    int2(4,2), int2(-2,4), int2(4,-2), int2(2,4),
    int2(8,0), int2(0,8), int2(7,7), int2(7,-7),
    int2(13,5), int2(-5,13), int2(13,-5), int2(5,13)
};
static const float3 luma = float3(0.2126,0.7152,0.0722);

// Approximate diffuse irradiance from a visible, lit neighbour. Suppress
// dark donors and preserve the hue of e.g. a red sofa or green plant.
float3 irradiance(float3 donor, float receiverY) {
    float3 energy = donor * donor;
    float light = lerp(dot(energy,luma), max(energy.r,max(energy.g,energy.b)), 0.32);
    return energy * smoothstep(0.06,0.48,light - 0.45 * receiverY);
}

float4 ps(float4 pos : SV_Position) : SV_Target {
    int2 uv = int2(pos.xy);
    int2 p = int2(pos.xy * scale);
    float4 color = scene[uv];
    float z = depth[p];
    if (!(z > 0 && z < 1) || abs(z-A) < 1e-7) return color;
    float w = B / (z-A);
    if (!(w > 0)) return color;
    float3 base = color.rgb * color.rgb;
    float receiverY = dot(base,luma);
    float fade = smoothstep(0.0009,0.0225,receiverY);
    if (fade == 0) return color;
    float inv = w / B;
    float orientation = sign(inv);
    float occ = 0;
    float3 reflected = 0;
    [loop] for (int i=0; i<16; ++i) {
        int2 delta = taps[i];
        int2 offset = int2(round(delta * scale));
        float r = length(offset * (pixelSize / scale));
        if (r <= 0 || r*w > 0.36) continue;
        float2 raw = float2(depth[p+offset],depth[p-offset]);
        // D24 quantization can turn a distant flat floor into a stair step.
        // Fade in above two raw-depth codes, suppressing flat/convex taps
        // before any colour reads or horizon reconstruction.
        float curvature = ((raw.x-z) + (raw.y-z)) * orientation;
        if (curvature <= 1.25e-7 || !all(raw > 0 && raw < 1)) continue;

        // (z_i - z) / (z - A) = w / w_i - 1. A projected slope with
        // positive sign faces the camera, regardless of reversed Z.
        float2 slope = (raw-z) * (inv / r);
        float2 horizon = slope * rsqrt(1 + slope*slope);
        float coverage = saturate((horizon.x + horizon.y - 0.047) * 1.18)
                       * smoothstep(1.25e-7,3e-7,curvature);
        if (coverage <= 0) continue;
        float steep = max(abs(slope.x),abs(slope.y));
        float reach = r*w * sqrt(1 + steep*steep);
        coverage *= (1-smoothstep(1.75,3.8,steep)) * (1-smoothstep(0.085,0.36,reach));

        // A step between two unrelated surfaces can mimic a shallow ramp at
        // long range. For large jumps require the elevated side to continue
        // in the same direction beyond the sample. Reject a flat cutout.
        float jump = max(slope.x,slope.y) * r / max(pixelSize.x,pixelSize.y);
        if (jump > 2.4) {
            int side = slope.x > slope.y ? 1 : -1;
            int2 ext = int2(round(0.4*offset));
            float beyond = depth[p + side*(offset+ext)];
            float atTap = side == 1 ? raw.x : raw.y;
            float expected = abs(atTap-z) * length(float2(ext)) / length(float2(offset));
            float trend = (beyond-atTap) * orientation / max(1e-8,expected);
            float continuation = (beyond > 0 && beyond < 1 && any(ext)) ?
                                  smoothstep(0.12,0.7,trend) : 0;
            coverage *= lerp(1,continuation,smoothstep(2.4,4.0,jump));
        }
        float weight = i<4 ? 0.12 : (i<8 ? 0.064 : (i<12 ? 0.04 : 0.026));
        float amount = weight * coverage;
        occ += amount;
        float2 facing = saturate(horizon);
        facing /= max(0.001,facing.x + facing.y);
        reflected += amount * (facing.x * irradiance(scene[uv+delta].rgb,receiverY) +
                               facing.y * irradiance(scene[uv-delta].rgb,receiverY));
    }
    if (occ < 0.0001) return color;
    // Diffuse return is paid out of the blocked ambient term. This gives
    // coloured penumbrae without an additive glow, even on a white source.
    float visibilityLoss = saturate(1.32 * occ) * strength * fade;
    float3 blocked = 0.31 * base;
    float3 bounce = min(0.88 * blocked, 0.13 * color.rgb * (reflected / occ));
    return float4(sqrt(max(0,base - visibilityLoss * (blocked - bounce))),color.a);
}
)";
        Ptr<ID3DBlob> v, p;
        constexpr UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3;
        if (FAILED(D3DCompile(shader,sizeof(shader)-1,"ts4-garden",nullptr,nullptr,"vs","vs_5_0",flags,0,&v,nullptr)) ||
            FAILED(D3DCompile(shader,sizeof(shader)-1,"ts4-garden",nullptr,nullptr,"ps","ps_5_0",flags,0,&p,nullptr)) ||
            FAILED(device_->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vs_)) ||
            FAILED(device_->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&ps_)))
            return false;
        D3D11_BUFFER_DESC b{};
        b.ByteWidth = 32;
        b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(device_->CreateBuffer(&b, nullptr, &params_));
    }
};
