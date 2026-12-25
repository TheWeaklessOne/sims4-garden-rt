#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>
#include <atomic>
#include <mutex>
#include <cstdio>
#include <cstdint>
#include <iterator>
#include <utility>
#include <memory>
#include "../native_lighting/capture.h"
#include "../native_lighting/weather.h"
#include "../emission/programs.h"
#include "../layers/layers.h"

namespace ts4dxr {
namespace material_detail {
#include "materials.h"
inline int lookup(UINT vs,UINT ps) noexcept {
    // Sorted by (vs,ps) at build time. Do not select by PS alone.
    unsigned lo=0,hi=unsigned(std::size(programs));
    const uint64_t key=uint64_t(vs)<<32|ps;
    while (lo<hi) {
        const unsigned mid=lo+(hi-lo)/2;
        const uint64_t have=uint64_t(programs[mid].vs)<<32|programs[mid].ps;
        if (have==key) return int(mid);
        if (have<key) lo=mid+1; else hi=mid;
    }
    return -1;
}
}

// Replays only known opaque draws, in their original command lists, with the
// existing VS, camera shift, input assembler, textures and samplers. Main
// color is unbound and depth is read-only. The target is cleared at Present
// for the next command stream. No readback and no map of a game texture.
class MaterialCapture {
    template<typename T> using Ptr=Microsoft::WRL::ComPtr<T>;
    std::mutex guard;
    std::atomic<bool> enabled{false},capturePCF{false};
    native::Capture lighting;
    layers::Capture layers;
    // Recording can race Present and resize. Pin the complete old generation
    // with an ordinary C++ shared_ptr. D3D, AddRef/Release and destruction
    // may call back into the add-on; none may run while holding guard.
    struct Resources {
        Ptr<ID3D11Texture2D> image;
        Ptr<ID3D11RenderTargetView> target;
        Ptr<ID3D11DepthStencilState> read;
        // The same behind the stencil test of the game.
        Ptr<ID3D11DepthStencilState> limited;
        // A slot is published once. Workers keep its generation alive.
        Ptr<ID3D11PixelShader> shaders[4][std::size(material_detail::programs)];
        UINT w{},h{};
        bool packed{};
    };
    std::shared_ptr<Resources> resources;
    UINT nextW=0,nextH=0;
    uint64_t revision=0;
    struct Statistics {
        uint64_t cold=0,draws=0,frames=0,delivered=0,skips=0,invalid=0,failed=0,recorded=0;
        uint64_t counts[8]{};
        uint64_t dirty=0,fridge=0,masked=0,missingOverlay=0,missingConstants=0,missingCutout=0;
        uint64_t weather=0,missingWeather=0;
        uint64_t mirrored=0;
    } stats;

    static bool validMap(ID3D11DeviceContext* ctx,UINT slot,UINT sampler,bool comparison=false) noexcept {
        Ptr<ID3D11ShaderResourceView> map;
        Ptr<ID3D11SamplerState> sample;
        ctx->PSGetShaderResources(slot,1,&map);
        ctx->PSGetSamplers(sampler,1,&sample);
        if (!map||!sample) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC m{};
        D3D11_SAMPLER_DESC s{};
        map->GetDesc(&m);sample->GetDesc(&s);
        return m.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D &&
            bool(D3D11_DECODE_IS_COMPARISON_FILTER(s.Filter))==comparison;
    }

    static bool constants(ID3D11DeviceContext* ctx,UINT rows,UINT slot=0) noexcept {
        Ptr<ID3D11Buffer> buffer;
        Ptr<ID3D11DeviceContext1> modern;
        UINT start=0,count=0;
        if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&modern))))
            modern->PSGetConstantBuffers1(slot,1,&buffer,&start,&count);
        else ctx->PSGetConstantBuffers(slot,1,&buffer);
        if (!buffer || (modern && count<rows)) return false;
        D3D11_BUFFER_DESC b{};buffer->GetDesc(&b);
        return start<=b.ByteWidth/16u && b.ByteWidth/16u-start>=rows;
    }

    static std::shared_ptr<Resources> create(ID3D11DeviceContext* ctx,UINT width,UINT height,bool packed) noexcept try {
        Ptr<ID3D11Device> d;
        ctx->GetDevice(&d);
        if (!d) return {};
        auto out=std::make_shared<Resources>();
        D3D11_DEPTH_STENCIL_DESC depth{};
        depth.DepthEnable=TRUE;
        depth.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;
        depth.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
        if (FAILED(d->CreateDepthStencilState(&depth,&out->read))) return {};
        depth.StencilEnable=TRUE;depth.StencilReadMask=D3D11_DEFAULT_STENCIL_READ_MASK;depth.StencilWriteMask=0;
        depth.FrontFace=depth.BackFace={D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_COMPARISON_EQUAL};
        if (FAILED(d->CreateDepthStencilState(&depth,&out->limited))) return {};
        D3D11_TEXTURE2D_DESC t{};
        t.Width=width;t.Height=height;t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
        t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;t.BindFlags=D3D11_BIND_RENDER_TARGET;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&out->image))||
            FAILED(d->CreateRenderTargetView(out->image.Get(),nullptr,&out->target))) return {};
        out->w=width;out->h=height;out->packed=packed;
        return out;
    } catch (const std::bad_alloc&) {return {};}

    struct Saved {
        Ptr<ID3D11DepthStencilView> z;
        Ptr<ID3D11RenderTargetView> rt;
        Ptr<ID3D11DepthStencilState> state;
        Ptr<ID3D11BlendState> blend;
        Ptr<ID3D11PixelShader> ps;
        UINT mask=~0u,stencil=0;
        float factors[4]{};
        D3D11_TEXTURE2D_DESC d{};
        bool mirrored=false,limited=false;
        bool get(ID3D11DeviceContext* ctx) noexcept {
            ID3D11RenderTargetView* slots[8]{};
            ctx->OMGetRenderTargets(8,slots,&z);
            rt.Attach(slots[0]);
            bool more=false;
            for (UINT i=1;i<8;i++) if (slots[i]) {slots[i]->Release();more=true;}
            if (!rt||!z||more) return false;
            Ptr<ID3D11Resource> src;
            Ptr<ID3D11Texture2D> texture;
            z->GetResource(&src);
            if (!src||FAILED(src.As(&texture))) return false;
            texture->GetDesc(&d);
            if (d.SampleDesc.Count!=1 || d.ArraySize!=1 || d.MipLevels!=1 ||
                d.Width<64 || d.Height<64 || d.Width>8192 || d.Height>8192) return false;
            UINT views=1;
            D3D11_VIEWPORT v{};
            ctx->RSGetViewports(&views,&v);
            if (views!=1 || v.TopLeftX!=0 || v.TopLeftY!=0 || v.MinDepth!=0 || v.MaxDepth!=1 ||
                !(v.Width>0 && v.Height>0 && v.Width<=d.Width && v.Height<=d.Height))return false;
            // A mirrored camera turns the winding of every mesh around, so the game
            // culls the other side for it. The main view has never done that. This
            // is known without the sequence of a mirror and without its matrix.
            Ptr<ID3D11RasterizerState> raster;
            ctx->RSGetState(&raster);
            if (raster) {
                D3D11_RASTERIZER_DESC rs{};raster->GetDesc(&rs);
                mirrored=rs.CullMode==D3D11_CULL_BACK;
                if (mirrored) return false;
            }
            ctx->OMGetDepthStencilState(&state,&stencil);
            if (state) {
                D3D11_DEPTH_STENCIL_DESC ds{};state->GetDesc(&ds);
                if (!ds.DepthEnable || ds.DepthWriteMask!=D3D11_DEPTH_WRITE_MASK_ALL ||
                    (ds.DepthFunc!=D3D11_COMPARISON_LESS_EQUAL&&ds.DepthFunc!=D3D11_COMPARISON_LESS)) return false;
                // The replay may not reach pixels where the game drew nothing. It
                // runs after the draw, so only operations that leave a passing
                // value in place allow the same comparison again.
                const auto same=[](const D3D11_DEPTH_STENCILOP_DESC& f) {
                    return f.StencilFunc==D3D11_COMPARISON_EQUAL &&
                        (f.StencilPassOp==D3D11_STENCIL_OP_KEEP||f.StencilPassOp==D3D11_STENCIL_OP_REPLACE);
                };
                limited=ds.StencilEnable && ds.StencilReadMask==D3D11_DEFAULT_STENCIL_READ_MASK && same(ds.FrontFace) && same(ds.BackFace);
            }
            ctx->OMGetBlendState(&blend,factors,&mask);
            if (blend) {
                D3D11_BLEND_DESC bs{};blend->GetDesc(&bs);
                if (bs.AlphaToCoverageEnable||bs.RenderTarget[0].BlendEnable) return false;
            }
            UINT n=0;
            ctx->PSGetShader(&ps,nullptr,&n);
            if (!ps||n) return false;
            Ptr<ID3D11GeometryShader> gs;
            Ptr<ID3D11DomainShader> ds;
            Ptr<ID3D11HullShader> hs;
            ctx->GSGetShader(&gs,nullptr,nullptr);
            ctx->DSGetShader(&ds,nullptr,nullptr);
            ctx->HSGetShader(&hs,nullptr,nullptr);
            return !gs&&!ds&&!hs;
        }
        void restore(ID3D11DeviceContext* ctx) noexcept {
            ctx->PSSetShader(ps.Get(),nullptr,0);
            ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,rt.GetAddressOf(),z.Get(),1,
                D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
            ctx->OMSetDepthStencilState(state.Get(),stencil);
            ctx->OMSetBlendState(blend.Get(),factors,mask);
        }
    };
    enum class InputError { None,Map,Overlay,Cutout,Constants,Weather };
    static InputError inputs(ID3D11DeviceContext* ctx,const material_detail::Program& p,bool pcf) noexcept {
        if (p.weather) return native::weatherInputs(ctx,p.vs,p.ps,pcf)?InputError::None:InputError::Weather;
        if (p.ps==0x2707a99fu) return InputError::None; // texture-free wall cut
        if (!validMap(ctx,p.slot,p.sampler,p.kind==5)) return InputError::Map;
        if (p.overlay && !validMap(ctx,p.overlay,p.overlaySampler)) return InputError::Overlay;
        if (p.cut && !validMap(ctx,2,1)) return InputError::Cutout;
        if (p.constantRows && !constants(ctx,p.constantRows)) return InputError::Constants;
        if (p.kind==6) {
            if (p.ps==0xcd229c8au) {
                if (!validMap(ctx,3,2) || !validMap(ctx,4,3)) return InputError::Map;
                if (!constants(ctx,13) || !constants(ctx,9,7)) return InputError::Constants;
            } else {
                const UINT maps=ts4emit::videoMaps(p.ps),rows=ts4emit::videoRows(p.ps);
                if (!maps||!rows) return InputError::Map;
                for (UINT i=1;i<maps;++i) if (!validMap(ctx,i,i)) return InputError::Map;
                if (!constants(ctx,rows)) return InputError::Constants;
            }
        }
        return InputError::None;
    }
    void count(const material_detail::Program& p) noexcept {
        stats.dirty+=p.overlay!=0;
        stats.masked+=p.cut!=0;
        stats.fridge+=p.ps==0x284540c5u;
        stats.weather+=p.weather!=0;
        ++stats.draws;++stats.recorded;++stats.counts[p.kind];
    }
public:
    void resetList(const void* key) noexcept {lighting.resetList(key);}
    void transferList(const void* dest,const void* source,bool execute) noexcept {
        lighting.transferList(dest,source,execute);
    }

    void draw(ID3D11DeviceContext* ctx,UINT vs,UINT ps,UINT n,UINT instances,UINT first,INT base,UINT start,
              bool indexed=true,const void* key=nullptr) noexcept {
        if (!enabled.load(std::memory_order_relaxed)||!ctx||!n||!instances) return;
        const bool layer=ts4dxr::layers::known(vs,ps);
        const bool full=!layer||ts4dxr::layers::fullMaterial(vs,ps);
        const int index=layer?-1:material_detail::lookup(vs,ps);
        if (!layer&&(index<0||(!indexed&&material_detail::programs[index].kind!=6))) return;
        const auto* recipe=layer?nullptr:&material_detail::programs[index];
        if (!ts4emit::enabled&&recipe&&recipe->kind==6&&ps!=0x2707a99fu) return;
        const bool pcf=capturePCF.load(std::memory_order_relaxed);
        if (recipe&&!pcf&&recipe->kind==5) return;
        Saved s;
        if (full&&!s.get(ctx)) {std::lock_guard lock(guard);++(s.mirrored?stats.mirrored:stats.skips);return;}
        const auto error=recipe?inputs(ctx,*recipe,pcf):InputError::None;
        // Hold both resource generations for the entire replay, including
        // restoration. acquire() validates the current PS and MRT dimensions.
        const auto extra=pcf&&full&&error==InputError::None ?
            lighting.acquire(ctx,vs,ps,key,s.d.Width,s.d.Height):native::Capture::Binding{};
        const int mode=extra.target()?(extra.hasInputs()?2:3):pcf?1:0;
        std::shared_ptr<Resources> active;
        ID3D11PixelShader* pixel=nullptr;
        {
            std::lock_guard lock(guard);
            if (!enabled.load(std::memory_order_relaxed)||pcf!=capturePCF.load(std::memory_order_relaxed)) return;
            if (!resources||resources->packed!=pcf||
                (full&&(s.d.Width!=resources->w||s.d.Height!=resources->h))) {
                // A weather-only lot can discover the dimensions too.
                if (full) {nextW=s.d.Width;nextH=s.d.Height;}
                ++stats.cold;return;
            }
            if (error!=InputError::None) {
                stats.missingOverlay+=error==InputError::Overlay;
                stats.missingCutout+=error==InputError::Cutout;
                stats.missingConstants+=error==InputError::Constants;
                stats.missingWeather+=error==InputError::Weather;
                ++stats.invalid;return;
            }
            active=resources;
            if (recipe) {
                pixel=active->shaders[mode][index].Get();
                if (pixel) count(*recipe);
            }
        }
        if (layer) {
            layers.draw(ctx,vs,ps,n,instances,first,base,start,active->target.Get(),active->w,active->h,
                        indexed,pcf,extra.target(),extra.room());
            return;
        }
        if (!pixel) {
            const auto& p=*recipe;
            const unsigned char* code[]={p.code,p.pcf,p.lit,p.nullLit};
            const unsigned size[]={p.size,p.pcfSize,p.litSize,p.nullLitSize};
            Ptr<ID3D11Device> d;
            Ptr<ID3D11PixelShader> fresh;
            ctx->GetDevice(&d);
            if (d) d->CreatePixelShader(code[mode],size[mode],nullptr,&fresh);
            std::lock_guard lock(guard);
            if (active!=resources||!enabled.load(std::memory_order_relaxed)) return;
            auto& current=active->shaders[mode][index];
            if (!current) current.Swap(fresh);
            if (!current) {++stats.failed;return;}
            pixel=current.Get();
            count(p);
        }
        ID3D11RenderTargetView* targets[]={active->target.Get(),extra.target(),extra.room()};
        const UINT slots=!extra.target()?1u:extra.room()?3u:2u;
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(slots,targets,s.z.Get(),slots,
            D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetDepthStencilState(s.limited?active->limited.Get():active->read.Get(),s.limited?s.stencil:0);
        ctx->OMSetBlendState(nullptr,nullptr,s.mask);
        ctx->PSSetShader(pixel,nullptr,0);
        if (!indexed) {
            if (instances==1&&!start) ctx->Draw(n,first);
            else ctx->DrawInstanced(n,instances,first,start);
        } else if (instances==1&&!start) ctx->DrawIndexed(n,first,base);
        else ctx->DrawIndexedInstanced(n,instances,first,base,start);
        s.restore(ctx);
        if (extra.target()) lighting.record(extra,key);
    }

    // Only the immediate thread publishes, resizes and clears the targets.
    void present(ID3D11DeviceContext* ctx,bool use,bool withPCF=false,bool withLighting=false,bool withRoom=false) noexcept {
        const bool enable=use&&ctx;
        std::shared_ptr<Resources> active,retired;
        UINT width=0,height=0;
        uint64_t token=0;
        {
            std::lock_guard lock(guard);
            capturePCF.store(enable&&withPCF,std::memory_order_relaxed);
            enabled.store(enable,std::memory_order_relaxed);
            token=++revision;
            if (enable) {
                ++stats.frames;
                stats.recorded=0;
                if (resources&&resources->packed==withPCF&&nextW==resources->w&&nextH==resources->h)
                    active=resources;
                else {width=nextW;height=nextH;}
            }
            if (!active) retired.swap(resources);
        }
        if (enable&&width&&height) {
            active=create(ctx,width,height,withPCF);
            std::lock_guard lock(guard);
            if (revision!=token) return;
            if (active) resources=active;
            else ++stats.failed;
        }
        lighting.present(ctx,enable&&withPCF&&withLighting,active?active->w:0,active?active->h:0,withRoom);
        if (active) {
            constexpr float blank[4]{};
            ctx->ClearRenderTargetView(active->target.Get(),blank);
        }
    }

    bool packed() const noexcept {return capturePCF.load(std::memory_order_relaxed);}

    // The returned pointer is borrowed by the immediate thread until Present.
    ID3D11Texture2D* texture(UINT width,UINT height) noexcept {
        std::lock_guard lock(guard);
        if (!enabled.load(std::memory_order_relaxed)||!resources||resources->w<width||resources->h<height) return nullptr;
        ++stats.delivered;
        return resources->image.Get();
    }

    ID3D11Texture2D* lightingTexture(UINT width,UINT height) noexcept {
        return lighting.texture(width,height);
    }
    ID3D11Texture2D* roomTexture(UINT width,UINT height) noexcept {
        return lighting.room(width,height);
    }

    void report(FILE* fp) {
        if (!fp) return;
        Statistics s;
        UINT w=0,h=0;
        bool pcf=false;
        {
            std::lock_guard lock(guard);
            if (resources) {w=resources->w;h=resources->h;}
            s=stats;pcf=packed();
        }
        std::fprintf(fp,"materials size=%ux%u frames=%llu drops=%llu draws=%llu published=%llu last=%llu floor=%llu wall=%llu counter=%llu static=%llu road=%llu ground=%llu pcf=%d skip=%llu missing=%llu errors=%llu\n",
            w,h,s.frames,s.cold,s.draws,s.delivered,s.recorded,s.counts[1],s.counts[2],s.counts[3],s.counts[4],s.counts[7],s.counts[5],int(pcf),s.skips,s.invalid,s.failed);
        std::fprintf(fp,"materialStates overlay=%llu phong284540c5=%llu cut=%llu nativeOnly=%llu missingOverlay=%llu missingConstants=%llu missingCutout=%llu weather=%llu missingWeather=%llu mirrored=%llu\n",
            s.dirty,s.fridge,s.masked,s.counts[6],s.missingOverlay,s.missingConstants,s.missingCutout,s.weather,s.missingWeather,s.mirrored);
        lighting.report(fp);
        layers.report(fp);
    }

    void reset() noexcept {
        std::shared_ptr<Resources> retired;
        {
            std::lock_guard lock(guard);
            ++revision;
            enabled=false;capturePCF=false;
            retired.swap(resources);
            nextW=nextH=0;
            stats={};
        }
        lighting.reset();
        layers.reset();
    }
};
}
