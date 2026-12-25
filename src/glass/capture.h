#pragma once
#include "resources.h"
#include <array>
#include <iterator>
#include <memory>
#include <cstdio>
#include <mutex>
#include <utility>

namespace ts4glass {
// Draw only the selected transparent passes with their live, jittered vertex
// shader. They must not be added as opaque occluders to any BLAS.
class Capture {
    template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
    std::mutex guard;
    std::atomic<bool> enabled{false};
    // Resources live as long as any recording thread is using this generation.
    // The guard covers bookkeeping and pointer swaps only. Never invoke
    // Direct3D or release a COM reference while holding it, including on errors.
    struct Resources {
        Ptr<ID3D11PixelShader> shaders[std::size(compiled::pane)];
        Ptr<ID3D11DepthStencilState> nearest;
        Ptr<ID3D11Texture2D> image;
        Ptr<ID3D11RenderTargetView> target;
        Ptr<ID3D11DepthStencilView> depth;
    };
    using Pin=std::shared_ptr<Resources>;
    Pin current;
    uint64_t generation=0;
    UINT w=0,h=0,nextW=0,nextH=0;
    uint64_t cold=0,frames=0,draws=0,delivered=0,rejected=0,missing=0,failed=0,blendedZ=0;
    uint64_t counts[std::size(compiled::pane)]{};
    bool written=false;

    // Only lists with a recorded pane replay are interesting. A replayed
    // immutable list belongs to every frame in which it actually executes.
    std::array<const void*,512> lists{};
    size_t used=0;
    bool conservative=false;
    size_t find(const void* key) const noexcept {
        for (size_t i=0;i<used;++i) if (lists[i]==key) return i;
        return used;
    }
    void mark(const void* key) noexcept {
        if (find(key)<used) return;
        if (!key || used==lists.size()) { conservative=true; return; }
        lists[used++]=key;
    }
    void forget(const void* key) noexcept {
        const auto i=find(key);
        if (i<used) lists[i]=lists[--used];
    }
    void discardTarget(Pin& retired) noexcept {
        ++generation;
        written=conservative=false; used=0;
        w=h=nextW=nextH=0;
        current.swap(retired);
    }
    static Pin create(ID3D11DeviceContext* ctx,UINT width,UINT height) noexcept try {
        Ptr<ID3D11Device> d; ctx->GetDevice(&d);
        if (!d) return {};
        auto fresh=std::make_shared<Resources>();
        D3D11_DEPTH_STENCIL_DESC a{};
        a.DepthEnable=TRUE; a.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;
        a.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
        if (FAILED(d->CreateDepthStencilState(&a,&fresh->nearest))) return {};
        D3D11_TEXTURE2D_DESC t{};
        t.Width=width; t.Height=height; t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
        t.Usage=D3D11_USAGE_DEFAULT; t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        t.BindFlags=D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        Ptr<ID3D11Texture2D> z;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&fresh->image)) ||
            FAILED(d->CreateRenderTargetView(fresh->image.Get(),nullptr,&fresh->target))) return {};
        // A private single-sample depth buffer resolves overlapping and
        // double-sided panes independently of draw order, including MSAA games.
        // The shader writes log W so 16 bits suffice even at the far end.
        t.Format=DXGI_FORMAT_D16_UNORM; t.BindFlags=D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&z)) ||
            FAILED(d->CreateDepthStencilView(z.Get(),nullptr,&fresh->depth))) return {};
        return fresh;
    } catch (const std::bad_alloc&) { return {}; }

    static void clear(ID3D11DeviceContext* ctx,const Pin& active) noexcept {
        constexpr float blank[4]{};
        ctx->ClearRenderTargetView(active->target.Get(),blank);
        ctx->ClearDepthStencilView(active->depth.Get(),D3D11_CLEAR_DEPTH,1.f,0);
    }

    struct Saved {
        Ptr<ID3D11DepthStencilView> z;
        Ptr<ID3D11RenderTargetView> color;
        Ptr<ID3D11DepthStencilState> state;
        Ptr<ID3D11BlendState> blend;
        Ptr<ID3D11PixelShader> ps;
        UINT mask=0,stencil=0;
        float factors[4]{};
        D3D11_TEXTURE2D_DESC desc{};
        bool writeZ=true;
        bool get(ID3D11DeviceContext* ctx) noexcept {
            ID3D11RenderTargetView* all[8]{};
            ctx->OMGetRenderTargets(8,all,&z);
            color.Attach(all[0]);
            bool more=false;
            for (UINT i=1;i<8;i++) if (all[i]) { all[i]->Release(); more=true; }
            if (!color || !z || more) return false;
            Ptr<ID3D11Resource> resource;
            Ptr<ID3D11Texture2D> texture;
            z->GetResource(&resource);
            if (!resource || FAILED(resource.As(&texture))) return false;
            texture->GetDesc(&desc);
            if (desc.ArraySize!=1 || desc.MipLevels!=1 || desc.Width<64 || desc.Height<64 ||
                desc.Width>8192 || desc.Height>8192) return false;
            D3D11_VIEWPORT v{}; UINT ports=1;
            ctx->RSGetViewports(&ports,&v);
            if (ports!=1 || v.TopLeftX!=0 || v.TopLeftY!=0 || v.MinDepth!=0 || v.MaxDepth!=1 ||
                !(v.Width>0 && v.Height>0 && v.Width<=desc.Width && v.Height<=desc.Height)) return false;
            Ptr<ID3D11RasterizerState> raster;
            ctx->RSGetState(&raster);
            if (!raster) return false;
            D3D11_RASTERIZER_DESC rs{}; raster->GetDesc(&rs);
            // The archive's FlatMirror subview uses reverse culling on the
            // same depth/color targets. Never feed that copy to the main eye.
            if (rs.CullMode==D3D11_CULL_BACK || rs.FrontCounterClockwise) return false;
            ctx->OMGetDepthStencilState(&state,&stencil);
            if (state) {
                D3D11_DEPTH_STENCIL_DESC ds{}; state->GetDesc(&ds);
                if (!ds.DepthEnable || (ds.DepthFunc!=D3D11_COMPARISON_LESS &&
                    ds.DepthFunc!=D3D11_COMPARISON_LESS_EQUAL)) return false;
                if (ds.StencilEnable &&
                    ((rs.CullMode!=D3D11_CULL_FRONT && ds.FrontFace.StencilFunc!=D3D11_COMPARISON_ALWAYS) ||
                     ds.BackFace.StencilFunc!=D3D11_COMPARISON_ALWAYS)) return false;
                writeZ=ds.DepthWriteMask==D3D11_DEPTH_WRITE_MASK_ALL;
            }
            ctx->OMGetBlendState(&blend,factors,&mask);
            if (!blend || !mask) return false;
            D3D11_BLEND_DESC bs{}; blend->GetDesc(&bs);
            const auto& rt=bs.RenderTarget[0];
            if (bs.AlphaToCoverageEnable || !rt.BlendEnable || !(rt.RenderTargetWriteMask&7) ||
                rt.BlendOp!=D3D11_BLEND_OP_ADD || rt.DestBlend!=D3D11_BLEND_INV_SRC_ALPHA ||
                (rt.SrcBlend!=D3D11_BLEND_SRC_ALPHA && rt.SrcBlend!=D3D11_BLEND_ONE)) return false;
            UINT classes=0; ctx->PSGetShader(&ps,nullptr,&classes);
            if (!ps || classes) return false;
            Ptr<ID3D11GeometryShader> gs;
            Ptr<ID3D11DomainShader> ds;
            Ptr<ID3D11HullShader> hs;
            ctx->GSGetShader(&gs,nullptr,nullptr);
            ctx->DSGetShader(&ds,nullptr,nullptr);
            ctx->HSGetShader(&hs,nullptr,nullptr);
            if (gs || ds || hs) return false;
            ID3D11Buffer* so[4]{};
            ctx->SOGetTargets(4,so);
            bool busy=false;
            for (auto* b:so) if (b) { b->Release(); busy=true; }
            return !busy;
        }
        void restore(ID3D11DeviceContext* ctx) noexcept {
            ctx->PSSetShader(ps.Get(),nullptr,0);
            ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,color.GetAddressOf(),z.Get(),1,
                D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
            ctx->OMSetDepthStencilState(state.Get(),stencil);
            ctx->OMSetBlendState(blend.Get(),factors,mask);
        }
    };
    static bool resources(ID3D11DeviceContext* ctx, unsigned kind) noexcept {
        const unsigned tex=kind==1 || kind>=11?2:kind>=7 && kind<=9?0:1;
        const unsigned sampler=kind==1 || kind>=10?1:0;
        detail::Sample diffuse, normal, spec, dirt;
        detail::SourceCB cb;
        if (!diffuse.get(ctx,tex,sampler) || !cb.get(ctx,compiled::pane[kind-1].rows)) return false;
        if (kind==13 || kind==14 || kind==17 || kind==18) return dirt.get(ctx,3,2) && normal.get(ctx,4,3) && spec.get(ctx,5,4);
        // MED oven and the real water puddle share b4978cf7/cdf03d39.
        // Accept only the observed oven material. A puddle is a six-index
        // quad with a 512x512 BC3 normal and a 32x32 BC3 specular texture.
        if (kind==16) return
            diffuse.matches(512,DXGI_FORMAT_BC3_UNORM) &&
            normal.get(ctx,3,2) && normal.matches(4,DXGI_FORMAT_BC3_UNORM) &&
            spec.get(ctx,4,3) && spec.matches(8,DXGI_FORMAT_B8G8R8A8_UNORM);
        return kind==3 || kind==10 ||
            (normal.get(ctx,tex+1,sampler+1) && spec.get(ctx,tex+2,sampler+2));
    }

public:
    void draw(ID3D11DeviceContext* ctx,UINT vs,UINT ps,UINT n,UINT instances,UINT first,
              INT base,UINT start,const void* key) noexcept {
        const unsigned kind=pane(vs,ps);
        if (!kind || !enabled.load(std::memory_order_relaxed) || !ctx || !n || !instances) return;
        // Reject unrelated alpha-tested quads (including puddles) before any
        // expensive state query. They are not missing appliance resources.
        if (kind==16 && (n!=12 || instances!=1)) return;
        Saved s;
        const bool valid=s.get(ctx);
        const bool supplied=valid && resources(ctx,kind);
        const bool immediate=ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE;
        Pin active;
        ID3D11PixelShader* pixel=nullptr;
        {
            std::lock_guard lock(guard);
            if (!enabled.load(std::memory_order_relaxed)) return;
            if (!valid) { ++rejected; return; }
            if (!supplied) { ++missing; return; }
            if (!current || s.desc.Width!=w || s.desc.Height!=h) {
                nextW=s.desc.Width; nextH=s.desc.Height; ++cold; return;
            }
            active=current;
            pixel=active->shaders[kind-1].Get();
        }
        // Each shader slot is initially empty, then immutable until the whole
        // generation retires. Competing first creations discard their local
        // duplicate only after releasing the guard.
        if (!pixel) {
            Ptr<ID3D11PixelShader> fresh;
            Ptr<ID3D11Device> d; ctx->GetDevice(&d);
            const auto& code=compiled::pane[kind-1];
            if (d) d->CreatePixelShader(code.bytes,code.size,nullptr,&fresh);
            std::lock_guard lock(guard);
            if (current!=active) return;
            auto& shader=active->shaders[kind-1];
            if (!shader) shader.Swap(fresh);
            pixel=shader.Get();
            if (!pixel) { ++failed; return; }
        }
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,active->target.GetAddressOf(),active->depth.Get(),1,
            D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetDepthStencilState(active->nearest.Get(),0);
        ctx->OMSetBlendState(nullptr,nullptr,~0u);
        ctx->PSSetShader(pixel,nullptr,0);
        if (instances==1 && !start) ctx->DrawIndexed(n,first,base);
        else ctx->DrawIndexedInstanced(n,instances,first,base,start);
        s.restore(ctx);
        std::lock_guard lock(guard);
        if (current!=active) return; // flushed during recording
        if (immediate) written=true;
        else mark(key);
        ++draws; ++counts[kind-1]; blendedZ+=s.writeZ;
    }
    void resetList(const void* key) noexcept {
        if (!enabled.load(std::memory_order_relaxed)) return;
        std::lock_guard lock(guard);
        forget(key);
    }
    void transferList(const void* dst, const void* src, bool execute) noexcept {
        if (dst==src || !enabled.load(std::memory_order_relaxed)) return;
        std::lock_guard lock(guard);
        const auto index=find(src);
        if (execute) { if (index<used) written=true; return; }
        if (index==used) { forget(dst); return; }
        forget(dst); forget(src); mark(dst);
    }
    void present(ID3D11DeviceContext* ctx,bool use) noexcept {
        Pin active;
        UINT width=0,height=0;
        bool dirty=false;
        uint64_t observed=0;
        {
            std::lock_guard lock(guard);
            enabled.store(use && ctx,std::memory_order_relaxed);
            if (!ctx || !use) { if (current || nextW) discardTarget(active); return; }
            ++frames;
            active=current;
            observed=generation;
            dirty=written || conservative;
            written=false;
            if (nextW && nextH && (!current || nextW!=w || nextH!=h)) {
                width=nextW; height=nextH;
            }
        }
        if (width) {
            auto fresh=create(ctx,width,height);
            if (fresh) {
                clear(ctx,fresh);
                std::lock_guard lock(guard);
                if (observed!=generation || !enabled.load(std::memory_order_relaxed)) return;
                ++generation;
                current.swap(fresh);
                w=width; h=height;
                written=conservative=false; used=0;
                return;
            }
            std::lock_guard lock(guard);
            if (observed==generation) ++failed;
        }
        if (dirty && active) clear(ctx,active);
    }
    // Query only on the immediate thread, before present(). No transfer
    // when the current frame did not execute a qualifying list.
    ID3D11Texture2D* texture(UINT width, UINT height) noexcept {
        std::lock_guard lock(guard);
        if (!enabled.load(std::memory_order_relaxed) || !current ||
            (!written && !conservative) || w<width || h<height) return nullptr;
        ++delivered;
        return current->image.Get();
    }
    void report(FILE* fp) {
        if (!fp) return;
        char line[768]{};
        {
            std::lock_guard lock(guard);
            std::snprintf(line,sizeof(line),"glass size=%ux%u frames=%llu cold=%llu draws=%llu zWrites=%llu published=%llu "
                "instanced=%llu phong=%llu lenses=%llu appliance=%llu overlay=%llu rejected=%llu missing=%llu errors=%llu trackingFallback=%d\n",
                w,h,frames,cold,draws,blendedZ,delivered,counts[0]+counts[1]+counts[2],
                counts[3]+counts[4]+counts[5]+counts[6]+counts[7]+counts[8],counts[9],
                counts[10]+counts[11]+counts[14]+counts[15],counts[12]+counts[13]+counts[16]+counts[17],
                rejected,missing,failed,int(conservative));
        }
        std::fputs(line,fp);
        const auto& a=detail::frames;
        std::fprintf(fp,"framesAlpha window0=%llu window1=%llu fence=%llu railing=%llu missing=%llu "
            "decoded=%llu partial=%llu triangles=%llu rejected=%llu\n",a.recorded[0].load(),
            a.recorded[1].load(),a.recorded[2].load(),a.recorded[3].load(),a.missing.load(),
            a.resolved.load(),a.cut.load(),a.triangles.load(),a.rejected.load());
    }
    void reset() noexcept {
        Pin retired;
        std::lock_guard lock(guard);
        enabled.store(false,std::memory_order_relaxed);
        discardTarget(retired);
        for (auto& c:counts) c=0;
        cold=frames=draws=delivered=rejected=missing=failed=blendedZ=0;
        detail::frames.clear();
    }
};
} // namespace ts4glass
