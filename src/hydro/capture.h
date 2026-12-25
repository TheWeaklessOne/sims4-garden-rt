#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <utility>

namespace ts4hydro {
namespace detail {
#include "bytecode.h"
enum Program : UINT { Native, Garden, Shore, Mirror, Rain, Count };
struct Shader { const unsigned char* data; size_t length; };
inline constexpr Shader shaders[]={
    {native,sizeof(native)},{garden,sizeof(garden)},{bank,sizeof(bank)},{mirror,sizeof(mirror)},
    {rain,sizeof(rain)}
};
inline Program select(UINT vs,UINT ps,bool patched) noexcept {
    if (vs==0xb5d25a39u && ps==0xb34948f3u) return patched?Garden:Native;
    if (vs==0x33a6e298u && ps==0x26dd301eu) return Shore;
    if (vs==0x19f451e8u && ps==0xad1ccfd0u) return Mirror;
    if (vs==0xf8c7229cu && ps==0xaa15e0e1u && !patched) return Rain;
    return Count;
}

// Recorders can run well ahead of the current Present. A saved command
// list can be replayed more than once. Only execution exposes its layers.
class Lists {
    struct Entry { const void* key{}; UINT flags{}; };
    std::array<Entry,128> entries{};
    size_t count{};
    size_t find(const void* key) const noexcept {
        for (size_t i=0;i<count;++i) if (entries[i].key==key) return i;
        return count;
    }
public:
    UINT submitted{};
    bool record(const void* c,bool immediate,Program p) noexcept {
        if (immediate) {submitted|=1u<<p;return true;}
        if (!c) return false;
        size_t i=find(c);
        if (i==count) {
            if (count==entries.size()) return false;
            entries[count++]={c,0};
        }
        entries[i].flags|=1u<<p;
        return true;
    }
    void reset(const void* c) noexcept {
        size_t i=find(c);
        if (i<count) entries[i]=entries[--count];
    }
    void transfer(const void* c,const void* from,bool execute) noexcept {
        if (!count || !c || !from || c==from) return;
        if (!execute) reset(c);
        size_t i=find(from);
        if (i==count) return;
        if (execute) submitted|=entries[i].flags;
        else entries[i].key=c;
    }
    void clear() noexcept {submitted=0;count=0;}
};

template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
struct ReplayState {
    enum Stage : UINT { Geometry, Raster, Targets, Viewport, Depth, Blend, Stages, Total };
    Stage stage=Geometry;
    bool mirrorClear{};
    Ptr<ID3D11RenderTargetView> color;
    Ptr<ID3D11DepthStencilView> z;
    Ptr<ID3D11BlendState> blend;
    Ptr<ID3D11DepthStencilState> depth;
    Ptr<ID3D11PixelShader> ps;
    D3D11_DEPTH_STENCIL_DESC safe{};
    UINT stencil{},samples{},w{},h{};
    float factors[4]{};

    bool inspect(ID3D11DeviceContext* ctx,Program program) noexcept {
        D3D11_PRIMITIVE_TOPOLOGY topology;
        ctx->IAGetPrimitiveTopology(&topology);
        if (topology!=D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) return false;
        stage=Raster;
        Ptr<ID3D11RasterizerState> rs;
        ctx->RSGetState(&rs);
        if (!rs) return false;
        D3D11_RASTERIZER_DESC raster{};
        rs->GetDesc(&raster);
        // In the recorded command streams the virtual camera reverses
        // culling for both Water and FlatMirror on the same DSV.
        if (raster.CullMode!=D3D11_CULL_FRONT || raster.FrontCounterClockwise) return false;

        stage=Targets;
        ID3D11RenderTargetView* slots[8]{};
        ctx->OMGetRenderTargets(8,slots,&z);
        color.Attach(slots[0]);
        bool more=false;
        for (UINT i=1;i<8;i++) if (slots[i]) {slots[i]->Release();more=true;}
        if (more || !z || !color) return false;
        Ptr<ID3D11Resource> res;
        Ptr<ID3D11Texture2D> tex;
        z->GetResource(&res);
        if (!res || FAILED(res.As(&tex))) return false;
        D3D11_TEXTURE2D_DESC desc{};
        tex->GetDesc(&desc);
        if (desc.SampleDesc.Count!=1 || desc.ArraySize!=1 || desc.MipLevels!=1 ||
            desc.Width<64 || desc.Height<64 || desc.Width>8192 || desc.Height>8192) return false;
        w=desc.Width;h=desc.Height;
        stage=Viewport;
        UINT views=1;
        D3D11_VIEWPORT vp{};
        ctx->RSGetViewports(&views,&vp);
        if (views!=1 || vp.TopLeftX!=0 || vp.TopLeftY!=0 || vp.MaxDepth!=1 ||
            !(vp.Width>0 && vp.Height>0 && vp.Width<=w && vp.Height<=h)) return false;
        if (vp.MinDepth!=0 && !(program==Mirror && vp.MinDepth==1)) return false;
        stage=Depth;
        ctx->OMGetDepthStencilState(&depth,&stencil);
        if (!depth) return false;
        depth->GetDesc(&safe);
        ctx->OMGetBlendState(&blend,factors,&samples);
        D3D11_BLEND_DESC bs{};
        if (blend) blend->GetDesc(&bs);
        // The middle setup draw clears Z to one through the mirror stencil.
        // It shares the VS/PS pair but has no real plane depth or color.
        if (vp.MinDepth==1) {
            stage=Viewport;
            mirrorClear=blend && bs.RenderTarget[0].RenderTargetWriteMask==0 &&
                safe.DepthEnable && safe.DepthWriteMask==D3D11_DEPTH_WRITE_MASK_ALL &&
                safe.DepthFunc==D3D11_COMPARISON_ALWAYS && safe.StencilEnable &&
                safe.BackFace.StencilFunc==D3D11_COMPARISON_EQUAL;
            return false;
        }
        if (bs.AlphaToCoverageEnable || !safe.DepthEnable) return false;
        if (program==Mirror) {
            if (safe.DepthWriteMask!=D3D11_DEPTH_WRITE_MASK_ALL) return false;
            // Replay after the real draw. A matching D24 value confirms the
            // plane even if that draw also changed its own stencil.
            safe.DepthFunc=D3D11_COMPARISON_EQUAL;
            safe.StencilEnable=FALSE;
        } else {
            if (safe.DepthWriteMask!=D3D11_DEPTH_WRITE_MASK_ZERO ||
                (safe.DepthFunc!=D3D11_COMPARISON_LESS_EQUAL && safe.DepthFunc!=D3D11_COMPARISON_LESS))
                return false;
            stage=Blend;
            const auto& rt=bs.RenderTarget[0];
            if (!blend || !rt.BlendEnable || rt.BlendOp!=D3D11_BLEND_OP_ADD ||
                rt.SrcBlend!=D3D11_BLEND_SRC_ALPHA || rt.DestBlend!=D3D11_BLEND_INV_SRC_ALPHA ||
                (rt.RenderTargetWriteMask&7)!=7) return false;
        }
        safe.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;
        safe.StencilWriteMask=0;
        for (auto* side:{&safe.FrontFace,&safe.BackFace}) {
            side->StencilPassOp=side->StencilFailOp=side->StencilDepthFailOp=D3D11_STENCIL_OP_KEEP;
            if (!safe.StencilEnable) side->StencilFunc=D3D11_COMPARISON_ALWAYS;
        }
        if (!safe.StencilEnable) safe.StencilReadMask=0;
        stage=Stages;
        UINT classes=0;
        ctx->PSGetShader(&ps,nullptr,&classes);
        Ptr<ID3D11GeometryShader> gs;
        Ptr<ID3D11HullShader> hs;
        Ptr<ID3D11DomainShader> ds;
        ctx->GSGetShader(&gs,nullptr,nullptr);
        ctx->HSGetShader(&hs,nullptr,nullptr);
        ctx->DSGetShader(&ds,nullptr,nullptr);
        ID3D11Buffer* output[4]{};
        ctx->SOGetTargets(4,output);
        bool so=false;
        for (auto* b:output) if (b) {so=true;b->Release();}
        return ps && !classes && !gs && !hs && !ds && !so;
    }
    static bool resources(ID3D11DeviceContext* ctx,Program p) noexcept {
        if (p==Mirror) return true;
        for (UINT i=0;i<(p==Shore?1u:p==Rain?4u:3u);++i) {
            Ptr<ID3D11ShaderResourceView> map;
            Ptr<ID3D11SamplerState> sample;
            ctx->PSGetShaderResources(i+1,1,&map);
            ctx->PSGetSamplers(i,1,&sample);
            if (!map || !sample) return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
            map->GetDesc(&d);
            if (d.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D) return false;
        }
        auto bound=[&](UINT slot,UINT registers) {
            Ptr<ID3D11Buffer> cb;
            ctx->PSGetConstantBuffers(slot,1,&cb);
            if (!cb) return false;
            D3D11_BUFFER_DESC b{};
            cb->GetDesc(&b);
            return b.ByteWidth>=registers*16u;
        };
        if (p==Shore) return bound(0,1)&&bound(3,10);
        return bound(0,11) && (p!=Rain || (bound(3,1)&&bound(4,1)));
    }
    void restore(ID3D11DeviceContext* ctx) noexcept {
        ctx->PSSetShader(ps.Get(),nullptr,0);
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,color.GetAddressOf(),z.Get(),1,
            D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetDepthStencilState(depth.Get(),stencil);
        ctx->OMSetBlendState(blend.Get(),factors,samples);
    }
};
} // detail

// Call only from the main view's replay-after scope, with the original
// (jittered) VS and bindings still active. The game draw is never replaced.
class Capture {
    template<class T> using Ptr=detail::Ptr<T>;
    std::mutex guard;
    static constexpr UINT mirrorBit=1u<<detail::Mirror;
    static constexpr UINT waterBits=((1u<<detail::Count)-1u)&~mirrorBit;
    std::atomic<UINT> enabled{};
    detail::Lists lists;
    // Recording workers can enter ReShade callbacks while the immediate
    // thread is executing a different list. Never hold guard across a D3D
    // call or COM object destruction. Snapshots also pin the old generation
    // for a worker racing the first Present after a resolution change.
    struct Resources {
        Ptr<ID3D11Texture2D> image;
        Ptr<ID3D11RenderTargetView> target;
        Ptr<ID3D11ShaderResourceView> view;
        Ptr<ID3D11PixelShader> shaders[detail::Count];
    };
    std::shared_ptr<Resources> resources;
    struct ReadState {D3D11_DEPTH_STENCIL_DESC desc{};Ptr<ID3D11DepthStencilState> state;};
    std::array<std::shared_ptr<ReadState>,detail::Count> read;
    UINT w{},h{},nextW{},nextH{};
    uint64_t frames{},draws[detail::Count]{},published{},idle{},cold{},rejected{},missing{},errors{},overflow{},mirrorClears{};
    std::array<uint64_t,detail::ReplayState::Total> refused{};

    static std::shared_ptr<Resources> create(ID3D11DeviceContext* ctx,UINT width,UINT height) noexcept try {
        Ptr<ID3D11Device> d;
        ctx->GetDevice(&d);
        if (!d) return {};
        auto out=std::make_shared<Resources>();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=width;desc.Height=height;
        desc.ArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
        desc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
        desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d->CreateTexture2D(&desc,nullptr,&out->image)) ||
            FAILED(d->CreateRenderTargetView(out->image.Get(),nullptr,&out->target)) ||
            FAILED(d->CreateShaderResourceView(out->image.Get(),nullptr,&out->view))) return {};
        for (UINT i=0;i<detail::Count;i++) {
            const auto& shader=detail::shaders[i];
            if (FAILED(d->CreatePixelShader(shader.data,shader.length,nullptr,&out->shaders[i]))) return {};
        }
        return out;
    } catch (const std::bad_alloc&) {return {};}
    static std::shared_ptr<ReadState> depthState(ID3D11DeviceContext* ctx,
                                                const D3D11_DEPTH_STENCIL_DESC& desc) noexcept try {
        auto out=std::make_shared<ReadState>();
        Ptr<ID3D11Device> d;
        ctx->GetDevice(&d);
        out->desc=desc;
        if (!d || FAILED(d->CreateDepthStencilState(&desc,&out->state))) return {};
        return out;
    } catch (const std::bad_alloc&) {return {};}
    bool ready(UINT width,UINT height) const noexcept {
        return enabled.load(std::memory_order_relaxed) && lists.submitted && resources &&
               width && height && width<=w && height<=h;
    }
public:
    void draw(ID3D11DeviceContext* ctx,UINT vs,UINT ps,UINT n,UINT instances,UINT first,INT base,
              UINT start,bool garden,const void* c) noexcept {
        auto p=detail::select(vs,ps,garden);
        if (p==detail::Count || !(enabled.load(std::memory_order_relaxed)&(1u<<p)) || !ctx || !n || !instances) return;
        detail::ReplayState state;
        const bool valid=state.inspect(ctx,p);
        const bool bound=valid && detail::ReplayState::resources(ctx,p);
        const bool immediate=ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE;
        std::shared_ptr<Resources> active;
        std::shared_ptr<ReadState> safe,retired;
        {
            std::lock_guard lock(guard);
            if (!(enabled.load(std::memory_order_relaxed)&(1u<<p))) return;
            if (state.mirrorClear) {++mirrorClears;return;}
            if (!valid) {++rejected;++refused[state.stage];return;}
            if (!bound) {++missing;return;}
            if (!resources || state.w!=w || state.h!=h) {
                nextW=state.w;nextH=state.h;++cold;return;
            }
            active=resources;
            if (read[p] && !std::memcmp(&read[p]->desc,&state.safe,sizeof(state.safe))) safe=read[p];
        }
        if (!safe) safe=depthState(ctx,state.safe);
        {
            std::lock_guard lock(guard);
            if (resources!=active) return;
            if (!safe) {++errors;return;}
            if (read[p]!=safe) {retired.swap(read[p]);read[p]=safe;}
            if (!lists.record(c,immediate,p)) {++overflow;return;}
            ++draws[p];
        }
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,active->target.GetAddressOf(),state.z.Get(),1,
            D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetDepthStencilState(safe->state.Get(),state.stencil);
        ctx->OMSetBlendState(nullptr,nullptr,state.samples);
        ctx->PSSetShader(active->shaders[p].Get(),nullptr,0);
        if (instances==1 && !start) ctx->DrawIndexed(n,first,base);
        else ctx->DrawIndexedInstanced(n,instances,first,base,start);
        state.restore(ctx);
    }
    void transferList(const void* c,const void* from,bool execute) noexcept {
        if (!enabled.load(std::memory_order_relaxed)) return;
        std::lock_guard lock(guard);
        lists.transfer(c,from,execute);
    }
    void resetList(const void* c) noexcept {
        std::lock_guard lock(guard);
        lists.reset(c);
    }
    void present(ID3D11DeviceContext* ctx,bool use) noexcept {present(ctx,use,use);}
    void present(ID3D11DeviceContext* ctx,bool water,bool mirror) noexcept {
        const UINT mask=ctx?((water?waterBits:0u)|(mirror?mirrorBit:0u)):0u;
        std::shared_ptr<Resources> active,retired;
        UINT width=0,height=0;
        {
            std::lock_guard lock(guard);
            if (enabled.exchange(mask,std::memory_order_relaxed)!=mask || !mask) {
                lists.clear();retired.swap(resources);w=h=nextW=nextH=0;
            }
            if (!mask) return;
            ++frames;
            if (nextW && nextH && (!resources || nextW!=w || nextH!=h)) {
                width=nextW;height=nextH;
            }
            if (lists.submitted) active=resources;
            lists.submitted=0;
        }
        if (width) {
            auto fresh=create(ctx,width,height);
            if (fresh) {
                active=fresh;
                std::lock_guard lock(guard);
                if (enabled.load(std::memory_order_relaxed)!=mask) return;
                resources.swap(fresh);
                w=width;h=height;
                lists.clear();
            } else {
                std::lock_guard lock(guard);
                ++errors;
            }
        }
        if (active) {
            constexpr float blank[4]{};
            ctx->ClearRenderTargetView(active->target.Get(),blank);
        }
    }
    ID3D11Texture2D* texture(UINT width,UINT height) noexcept {
        std::lock_guard lock(guard);
        if (!ready(width,height)) {++idle;return nullptr;}
        ++published;
        return resources->image.Get();
    }
    ID3D11ShaderResourceView* srv(UINT width,UINT height) noexcept {
        std::lock_guard lock(guard);
        return ready(width,height)?resources->view.Get():nullptr;
    }
    bool hasMirror() noexcept {
        std::lock_guard lock(guard);
        return (lists.submitted&(1u<<detail::Mirror))!=0;
    }
    void report(FILE* fp) {
        if (!fp) return;
        char line[800];
        {
            std::lock_guard lock(guard);
            std::snprintf(line,sizeof(line),"hydro size=%ux%u frames=%llu native=%llu garden=%llu shore=%llu mirror=%llu published=%llu idle=%llu cold=%llu rejected=%llu missing=%llu overflow=%llu errors=%llu rain=%llu mirrorClear=%llu rejectGeometry=%llu rejectRaster=%llu rejectTargets=%llu rejectViewport=%llu rejectDepth=%llu rejectBlend=%llu rejectStages=%llu\n",
                w,h,frames,draws[0],draws[1],draws[2],draws[3],published,idle,cold,rejected,missing,overflow,errors,
                draws[4],mirrorClears,refused[0],refused[1],refused[2],refused[3],refused[4],refused[5],refused[6]);
        }
        std::fputs(line,fp);
    }
    void reset() noexcept {
        std::shared_ptr<Resources> retired;
        decltype(read) old;
        std::lock_guard lock(guard);
        enabled.store(0,std::memory_order_relaxed);
        lists.clear();retired.swap(resources);old.swap(read);w=h=nextW=nextH=0;
        for (auto& d:draws) d=0;
        refused.fill(0);
        frames=published=idle=cold=rejected=missing=errors=overflow=mirrorClears=0;
    }
};
} // namespace ts4hydro
