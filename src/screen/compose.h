#pragma once

#include "passes.h"
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstring>

#include "material_pass.h"

namespace ts4screen {

// Borrowed for the duration of the callback. Color is RGBA16F LDR in the
// game's stored byte domain (no linearization or tone mapping).
struct Input {
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Texture2D* color = nullptr;
    ID3D11DepthStencilView* depth = nullptr;
    uint32_t width = 0, height = 0, outWidth = 0, outHeight = 0;
    uint64_t frame = 0;
    MaterialInputs* material = nullptr;
};

namespace detail {
template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
struct Surface : Image {
    Ptr<ID3D11RenderTargetView> view;
    Ptr<ID3D11DepthStencilView> depth;
};

inline Ptr<ID3D11Texture2D> textureOf(ID3D11View* view) {
    Ptr<ID3D11Resource> res;
    Ptr<ID3D11Texture2D> tex;
    if (view) view->GetResource(res.GetAddressOf());
    if (res) res.As(&tex);
    return tex;
}

inline DXGI_FORMAT storage(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

inline Image inspect(ID3D11View* view) {
    const auto tex = textureOf(view);
    if (!tex) return {};
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    if (d.ArraySize != 1 || d.MipLevels != 1 || !d.SampleDesc.Count ||
        d.Usage != D3D11_USAGE_DEFAULT || storage(d.Format) == DXGI_FORMAT_UNKNOWN)
        return {};
    return {uint64_t(tex.Get()), 0, {d.Width, d.Height}, {d.Width, d.Height}, d.SampleDesc.Count, uint32_t(d.Format)};
}

inline Surface boundTarget(ID3D11DeviceContext* ctx) {
    Surface s;
    if (!ctx) return s;
    ctx->OMGetRenderTargets(1, s.view.GetAddressOf(), s.depth.GetAddressOf());
    if (!s.view) return {};
    static_cast<Image&>(s) = inspect(s.view.Get());
    if (!s.id) return {};
    D3D11_RENDER_TARGET_VIEW_DESC v{};
    s.view->GetDesc(&v);
    if (v.Format != storage(DXGI_FORMAT(s.format)) ||
        (v.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D &&
         v.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2DMS)) return {};
    D3D11_VIEWPORT vp[2]{};
    UINT count = 2;
    ctx->RSGetViewports(&count, vp);
    if (count != 1 || vp[0].TopLeftX != 0 || vp[0].TopLeftY != 0 ||
        !(vp[0].Width >= 1 && vp[0].Width <= float(s.texture.width) &&
          vp[0].Height >= 1 && vp[0].Height <= float(s.texture.height)) ||
        vp[0].Width != std::floor(vp[0].Width) || vp[0].Height != std::floor(vp[0].Height))
        return {};
    s.active = {uint32_t(vp[0].Width), uint32_t(vp[0].Height)};
    if (s.depth) {
        D3D11_DEPTH_STENCIL_VIEW_DESC zv{};
        s.depth->GetDesc(&zv);
        if (zv.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2D &&
            zv.ViewDimension != D3D11_DSV_DIMENSION_TEXTURE2DMS) return {};
        const auto z = textureOf(s.depth.Get());
        if (!z) return {};
        D3D11_TEXTURE2D_DESC d{};
        z->GetDesc(&d);
        if (d.ArraySize != 1 || d.MipLevels != 1 || d.Width != s.texture.width ||
            d.Height != s.texture.height || d.SampleDesc.Count != s.samples) return {};
        s.depthId = uint64_t(z.Get());
    }
    return s;
}

// Interface draws may use any viewport and any format. Only the identity and
// the full size of their colour target matter.
inline Surface colorTarget(ID3D11DeviceContext* ctx) {
    Surface s;
    if (!ctx) return s;
    ctx->OMGetRenderTargets(1, s.view.GetAddressOf(), s.depth.GetAddressOf());
    const auto tex = textureOf(s.view.Get());
    if (!tex) return {};
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    static_cast<Image&>(s) = {uint64_t(tex.Get()), uint64_t(textureOf(s.depth.Get()).Get()),
        {d.Width, d.Height}, {d.Width, d.Height}, d.SampleDesc.Count, uint32_t(d.Format)};
    return s;
}

inline uint64_t sourceId(ID3D11DeviceContext* ctx, bool compute) {
    Ptr<ID3D11ShaderResourceView> source;
    if (compute) ctx->CSGetShaderResources(0, 1, source.GetAddressOf());
    else ctx->PSGetShaderResources(0, 1, source.GetAddressOf());
    return uint64_t(textureOf(source.Get()).Get());
}

// All work (including NGX and auxiliary shaders) runs in a separate immediate
// context state. A failed callback, a missing resource or an exception can
// never leave our RTV, UAV, shaders, scissor, predicate or viewport installed.
class ScopedState {
    Ptr<ID3D11DeviceContext1> ctx;
    Ptr<ID3DDeviceContextState> saved;
public:
    ScopedState(ID3D11DeviceContext* c, ID3DDeviceContextState* privateState) {
        if (privateState && SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&ctx)))) {
            ctx->SwapDeviceContextState(privateState, &saved);
            if (saved) ctx->ClearState();
        }
    }
    ScopedState(const ScopedState&) = delete;
    ScopedState& operator=(const ScopedState&) = delete;
    explicit operator bool() const { return bool(saved); }
    ~ScopedState() {
        if (saved) {
            ctx->ClearState();
            ctx->SwapDeviceContextState(saved.Get(), nullptr);
        }
    }
};

enum class Transfer : unsigned {
    Ready, Applied, NoImmediate, BadTexture, Pipeline, Resources, State, Callback, Output, Exception
};
inline const char* text(Transfer r) {
    switch (r) {
    case Transfer::Ready: return "ready";
    case Transfer::Applied: return "written";
    case Transfer::NoImmediate: return "not_immediate";
    case Transfer::BadTexture: return "invalid_rt_or_z";
    case Transfer::Pipeline: return "pipeline_failed";
    case Transfer::Resources: return "copy_resources_failed";
    case Transfer::State: return "context_state_failed";
    case Transfer::Callback: return "no_ngx_output";
    case Transfer::Output: return "wrong_output_size_or_format";
    case Transfer::Exception: return "callback_exception";
    }
    return "unknown";
}

class Composer {
    MaterialPass events_;
    Ptr<ID3D11Device> device_;
    Ptr<ID3DDeviceContextState> private_;
    Ptr<ID3D11VertexShader> vs_;
    Ptr<ID3D11PixelShader> ps_;
    Ptr<ID3D11BlendState> rgb_;
    Ptr<ID3D11Texture2D> resolve_, color_;
    Ptr<ID3D11ShaderResourceView> read_;
    Ptr<ID3D11RenderTargetView> write_;
    Size copySize_{}, inputSize_{};
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    HRESULT hr_ = S_OK;
    D3D11_TEXTURE2D_DESC colorDesc_{};
    bool sameDevice_ = false;

    bool ok(HRESULT hr) { if (FAILED(hr)) hr_ = hr; return SUCCEEDED(hr); }

    bool pipeline() {
        if (private_ && vs_ && ps_ && rgb_) return true;
        const D3D_FEATURE_LEVEL fl = device_->GetFeatureLevel();
        Ptr<ID3D11Device1> d1;
        if (fl < D3D_FEATURE_LEVEL_11_0 || !ok(device_.As(&d1))) return false;
        if (!ok(d1->CreateDeviceContextState(0, &fl, 1, D3D11_SDK_VERSION,
            __uuidof(ID3D11Device), nullptr, private_.ReleaseAndGetAddressOf()))) return false;
        static constexpr char shader[] = R"(
Texture2D<float4> source : register(t0);
float4 vertex(uint i : SV_VertexID) : SV_Position {
    return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1);
}
float4 pixel(float4 p : SV_Position) : SV_Target {
    return source.Load(int3(int2(p.xy), 0));
})";
        Ptr<ID3DBlob> code;
        auto compile = [&](const char* entry, const char* target) {
            return ok(D3DCompile(shader, sizeof(shader)-1, "ts4_screen", nullptr, nullptr, entry,
                target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.ReleaseAndGetAddressOf(), nullptr));
        };
        if (!compile("vertex", "vs_5_0") || !ok(device_->CreateVertexShader(
            code->GetBufferPointer(), code->GetBufferSize(), nullptr, vs_.ReleaseAndGetAddressOf()))) return false;
        if (!compile("pixel", "ps_5_0") || !ok(device_->CreatePixelShader(
            code->GetBufferPointer(), code->GetBufferSize(), nullptr, ps_.ReleaseAndGetAddressOf()))) return false;
        D3D11_BLEND_DESC blend{};
        auto& rt = blend.RenderTarget[0];
        rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
        rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_ZERO;
        rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        // Never trust the alpha channel returned by reconstruction. TS4 uses
        // this channel for several effects and the upcoming HUD composition.
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED |
            D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
        return ok(device_->CreateBlendState(&blend, rgb_.ReleaseAndGetAddressOf()));
    }

    bool resources(const Surface& in) {
        const auto fmt = storage(DXGI_FORMAT(in.format));
        if (fmt == DXGI_FORMAT_UNKNOWN) return false;
        if (in.texture == copySize_ && in.active == inputSize_ && fmt == format_ && read_ && write_)
            return true;
        if (in.samples > 1) {
            UINT flags = 0;
            if (!ok(device_->CheckFormatSupport(fmt, &flags)) ||
                !(flags & D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE)) return false;
        }
        D3D11_TEXTURE2D_DESC d{};
        d.Width = in.texture.width; d.Height = in.texture.height;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = fmt; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        Ptr<ID3D11Texture2D> resolve, color;
        Ptr<ID3D11ShaderResourceView> read;
        Ptr<ID3D11RenderTargetView> write;
        if (!ok(device_->CreateTexture2D(&d, nullptr, &resolve)) ||
            !ok(device_->CreateShaderResourceView(resolve.Get(), nullptr, &read))) return false;
        d.Width = in.active.width; d.Height = in.active.height;
        d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.BindFlags |= D3D11_BIND_RENDER_TARGET;
        if (!ok(device_->CreateTexture2D(&d, nullptr, &color)) ||
            !ok(device_->CreateRenderTargetView(color.Get(), nullptr, &write))) return false;
        resolve_ = std::move(resolve); color_ = std::move(color);
        read_ = std::move(read); write_ = std::move(write);
        copySize_ = in.texture; inputSize_ = in.active; format_ = fmt;
        color_->GetDesc(&colorDesc_);
        Ptr<ID3D11Device> owner;
        color_->GetDevice(&owner);
        sameDevice_ = owner.Get() == device_.Get();
        return true;
    }

    void pass(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* srv,
              ID3D11RenderTargetView* rtv, Size size, bool keepAlpha,
              ID3D11PixelShader* alternate=nullptr) const {
        const D3D11_VIEWPORT vp = {0, 0, float(size.width), float(size.height), 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs_.Get(), nullptr, 0);
        ctx->PSSetShader(alternate ? alternate : ps_.Get(), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &srv);
        ctx->OMSetBlendState(keepAlpha ? rgb_.Get() : nullptr, nullptr, ~0u);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView* empty = nullptr;
        ctx->PSSetShaderResources(0, 1, &empty);
    }

    bool validOutput(ID3D11ShaderResourceView* srv, Size out) const {
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        srv->GetDesc(&v);
        if (v.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
            v.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D || v.Texture2D.MostDetailedMip != 0) return false;
        const auto tex = textureOf(srv);
        if (!tex) return false;
        D3D11_TEXTURE2D_DESC d{};
        tex->GetDesc(&d);
        if (d.Width != out.width || d.Height != out.height || d.SampleDesc.Count != 1 || d.ArraySize != 1)
            return false;
        Ptr<ID3D11Device> a, b;
        tex->GetDevice(&a);
        color_->GetDevice(&b);
        return a.Get() == b.Get();
    }

public:
    void clear() { *this = {}; }
    uint64_t eventDraws() const { return events_.draws; }
    uint64_t eventSeeds() const { return events_.seeds; }
    uint64_t eventErrors() const { return events_.errors; }
    uint64_t eventMoving() const { return events_.moving; }
    HRESULT status() const { return hr_; }
    const D3D11_TEXTURE2D_DESC& colorDesc() const { return colorDesc_; }
    bool sameDevice() const { return sameDevice_; }
    template<typename Evaluate>
    Transfer apply(ID3D11DeviceContext* ctx, const Stage<Surface>& input,
                   uint64_t frame, Evaluate&& evaluate) {
        if (!ctx || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return Transfer::NoImmediate;
        const auto& in = input.scene;
        const auto& out = input.hud;
        const auto src = textureOf(in.view.Get());
        if (!src || !out.view || !input.world.depth || !in.valid() || !out.valid() ||
            out.texture != out.active) return Transfer::BadTexture;
        Ptr<ID3D11Device> dev;
        ctx->GetDevice(&dev);
        if (dev.Get() != device_.Get()) { clear(); device_ = std::move(dev); }
        hr_ = S_OK;
        if (!pipeline()) return Transfer::Pipeline;
        if (!resources(in)) return Transfer::Resources;
        ScopedState isolated(ctx, private_.Get());
        if (!isolated) return Transfer::State;
        // Resolve into a matching *typed* format, then convert in a shader.
        // BGRA/RGBA to FP16 directly via ResolveSubresource is illegal.
        if (in.samples > 1) ctx->ResolveSubresource(resolve_.Get(), 0, src.Get(), 0, format_);
        else ctx->CopyResource(resolve_.Get(), src.Get());
        pass(ctx, read_.Get(), write_.Get(), in.active, false);
        ctx->ClearState();
        MaterialInputs guides{};
        const Input x{ctx, color_.Get(), input.world.depth.Get(), in.active.width, in.active.height,
            out.active.width, out.active.height, frame, &guides};
        Ptr<ID3D11ShaderResourceView> output;
        try {
            output = evaluate(x);
        } catch (...) {
            return Transfer::Exception;
        }
        if (!output) return Transfer::Callback;
        if (!validOutput(output.Get(), out.active)) return Transfer::Output;
        ctx->ClearState();
        auto* post = events_.begin(device_.Get(),ctx,guides,frame,x.width,x.height,x.outWidth,x.outHeight);
        pass(ctx, output.Get(), out.view.Get(), out.active, true,post);
        events_.end(ctx,guides,post!=nullptr);
        return Transfer::Applied;
    }
};
} // namespace detail
} // namespace ts4screen
