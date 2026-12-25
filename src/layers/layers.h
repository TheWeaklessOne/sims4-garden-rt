#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <bit>
#include <cstring>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>

namespace ts4dxr::layers {
namespace detail {
enum class Kind : unsigned { Dust, Burn, Leaf, Rug, SnowModel, Dry, Rain, SnowFloor, Puddle, Decal, Count };
struct Shader {const unsigned char* data; UINT size;};
struct Program {
    UINT vs,ps;
    Kind kind;
    unsigned short regular,pcf,resources,samplers;
    unsigned char seasonRows,shadowRows;
};
#include "programs.h"
inline constexpr bool full(Kind kind) noexcept {
    return kind==Kind::Dry || kind==Kind::Rain || kind==Kind::SnowFloor;
}
inline constexpr const Program* lookup(UINT vs,UINT ps) noexcept {
    if(!vs || !ps)return nullptr;
    const auto key=(uint64_t(vs)<<32)|ps;
    unsigned lo=0,hi=unsigned(std::size(entries));
    while(lo<hi){
        const auto mid=lo+(hi-lo)/2;
        const auto& p=entries[mid];
        const auto have=(uint64_t(p.vs)<<32)|p.ps;
        if(have==key){
            return &p;
        }
        if(have<key)lo=mid+1;else hi=mid;
    }
    return nullptr;
}

template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;
inline bool constants(ID3D11DeviceContext* ctx,UINT slot,UINT rows) noexcept {
    if(!rows)return true;
    Ptr<ID3D11Buffer> buffer;
    Ptr<ID3D11DeviceContext1> modern;
    UINT first=0,count=0;
    if(SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&modern))))
        modern->PSGetConstantBuffers1(slot,1,&buffer,&first,&count);
    else ctx->PSGetConstantBuffers(slot,1,&buffer);
    if(!buffer||(modern&&count<rows))return false;
    D3D11_BUFFER_DESC b{}; buffer->GetDesc(&b);
    return first<=b.ByteWidth/16u && b.ByteWidth/16u-first>=rows;
}
// For Dust a missing channel would read as A=1 even in a cleared R8 mask.
// Only an actual opacity field is evidence for attenuating a whole floor.
inline constexpr bool dustAlpha(DXGI_FORMAT format) noexcept {
    switch(format){
    case DXGI_FORMAT_A8_UNORM:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_B5G5R5A1_UNORM:
    case DXGI_FORMAT_B4G4R4A4_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_BC1_UNORM:case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_UNORM:case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM:case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC7_UNORM:case DXGI_FORMAT_BC7_UNORM_SRGB:
        return true;
    default:return false;
    }
}
inline bool inputs(ID3D11DeviceContext* ctx,const Program& p,bool pcf) noexcept {
    const bool shadow=pcf&&p.shadowRows;
    const bool wet=p.kind==Kind::Puddle;
    if(!constants(ctx,3,p.seasonRows)||!constants(ctx,0,wet?14u:shadow?p.shadowRows:0u))return false;
    for(unsigned flags=p.resources|(shadow?1u:0u);flags;flags&=flags-1){
        Ptr<ID3D11ShaderResourceView> map;
        const UINT slot=UINT(std::countr_zero(flags));
        ctx->PSGetShaderResources(slot,1,&map);
        if(!map)return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};map->GetDesc(&d);
        if(d.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D)return false;
        if((p.kind==Kind::Dust||p.kind==Kind::Decal)&&!dustAlpha(d.Format))return false;
        if(wet){
            // Same shader as stove and mirror glass. Require all three
            // full-resolution views before even submitting the replay.
            if(d.Format!=DXGI_FORMAT_BC3_UNORM||d.Texture2D.MostDetailedMip!=0)return false;
            Ptr<ID3D11Resource> src;
            Ptr<ID3D11Texture2D> texture;
            map->GetResource(&src);
            if(!src||FAILED(src.As(&texture)))return false;
            D3D11_TEXTURE2D_DESC t{};texture->GetDesc(&t);
            const UINT side=slot==4?32u:512u;
            if(t.Width!=side||t.Height!=side||t.SampleDesc.Count!=1||t.ArraySize!=1)return false;
        }
    }
    for(unsigned flags=p.samplers|(shadow?32u:0u);flags;flags&=flags-1){
        const UINT slot=UINT(std::countr_zero(flags));
        Ptr<ID3D11SamplerState> sample;
        ctx->PSGetSamplers(slot,1,&sample);
        if(!sample)return false;
        D3D11_SAMPLER_DESC d{};sample->GetDesc(&d);
        if(bool(D3D11_DECODE_IS_COMPARISON_FILTER(d.Filter))!=(shadow&&slot==5u))return false;
    }
    return true;
}
inline bool sameSize(ID3D11View* view,UINT w,UINT h) noexcept {
    Ptr<ID3D11Resource> src;
    Ptr<ID3D11Texture2D> texture;
    view->GetResource(&src);
    if(!src||FAILED(src.As(&texture)))return false;
    D3D11_TEXTURE2D_DESC d{};texture->GetDesc(&d);
    return d.Width==w&&d.Height==h&&d.SampleDesc.Count==1&&d.ArraySize==1&&d.MipLevels==1;
}

// A layer can use blending with no depth writes. Preserve the actual DSV test,
// including stencil and raster depth bias. Never replay a second game MRT or
// alter which samples pass alpha-to-coverage.
struct Saved {
    Ptr<ID3D11DepthStencilView> z;
    Ptr<ID3D11RenderTargetView> rt;
    Ptr<ID3D11DepthStencilState> state;
    Ptr<ID3D11BlendState> blend;
    Ptr<ID3D11PixelShader> ps;
    D3D11_DEPTH_STENCIL_DESC depth{};
    UINT mask=~0u,stencil=0;
    float factors[4]{};
    bool get(ID3D11DeviceContext* ctx,UINT w,UINT h,bool floor,bool wet) noexcept {
        ID3D11RenderTargetView* slots[8]{};
        ctx->OMGetRenderTargets(8,slots,&z);
        rt.Attach(slots[0]);
        bool more=false;
        for(UINT i=1;i<8;i++)if(slots[i]){slots[i]->Release();more=true;}
        if(!rt||!z||more||!sameSize(z.Get(),w,h))return false;
        UINT views=1;
        D3D11_VIEWPORT v{};
        ctx->RSGetViewports(&views,&v);
        if(views!=1||v.TopLeftX!=0||v.TopLeftY!=0||v.MinDepth!=0||v.MaxDepth!=1||
           !(v.Width>0&&v.Height>0&&v.Width<=w&&v.Height<=h))return false;
        // A mirrored camera culls the other side, see MaterialCapture.
        Ptr<ID3D11RasterizerState> raster;
        ctx->RSGetState(&raster);
        if(raster){
            D3D11_RASTERIZER_DESC rs{};raster->GetDesc(&rs);
            if(rs.CullMode==D3D11_CULL_BACK)return false;
        }
        ctx->OMGetDepthStencilState(&state,&stencil);
        if(state)state->GetDesc(&depth);
        else {
            depth.DepthEnable=TRUE;
            depth.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;
            depth.DepthFunc=D3D11_COMPARISON_LESS;
        }
        if(!depth.DepthEnable||
           (depth.DepthFunc!=D3D11_COMPARISON_LESS_EQUAL&&depth.DepthFunc!=D3D11_COMPARISON_LESS&&
            depth.DepthFunc!=D3D11_COMPARISON_EQUAL))return false;
        if(floor&&depth.DepthWriteMask!=D3D11_DEPTH_WRITE_MASK_ALL)return false;
        if(wet&&(depth.DepthWriteMask!=D3D11_DEPTH_WRITE_MASK_ZERO||depth.StencilEnable||
                 depth.DepthFunc!=D3D11_COMPARISON_LESS_EQUAL))return false;
        // A depth-writing draw may already have run inside the jitter scope.
        // Overlays that did not touch Z keep the exact original comparison.
        if(depth.DepthWriteMask==D3D11_DEPTH_WRITE_MASK_ALL&&depth.DepthFunc==D3D11_COMPARISON_LESS)
            depth.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
        depth.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;
        depth.StencilWriteMask=0;
        ctx->OMGetBlendState(&blend,factors,&mask);
        if(!(mask&1)||(wet&&!blend))return false;
        if(blend){
            D3D11_BLEND_DESC bs{}; blend->GetDesc(&bs);
            if(bs.AlphaToCoverageEnable||!(bs.RenderTarget[0].RenderTargetWriteMask&7)||
               (floor&&bs.RenderTarget[0].BlendEnable))return false;
            if(wet&&(!bs.RenderTarget[0].BlendEnable||bs.RenderTarget[0].RenderTargetWriteMask!=7))return false;
        }
        UINT n=0;
        ctx->PSGetShader(&ps,nullptr,&n);
        if(!ps||n)return false;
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
} // namespace detail

inline constexpr bool known(UINT vs,UINT ps) noexcept {return detail::lookup(vs,ps)!=nullptr;}
inline constexpr bool fullMaterial(UINT vs,UINT ps) noexcept {
    const auto* p=detail::lookup(vs,ps);
    return p&&detail::full(p->kind);
}

// The parent pins target and lighting outside its lock. Keep all D3D calls,
// COM reference changes and destruction outside the cache lock as well:
// deferred contexts may own a device lock when intercepted. The VS, source
// SRVs, CBs, samplers, scissors and viewport stay bound throughout.
class Capture {
    template<class T> using Ptr=detail::Ptr<T>;
    struct Stage {
        ID3D11Device* owner{}; // held alive by shader
        Ptr<ID3D11PixelShader> shader;
        Ptr<ID3D11BlendState> blend;
    };
    struct Test {
        ID3D11Device* owner{};
        D3D11_DEPTH_STENCIL_DESC desc{};
        Ptr<ID3D11DepthStencilState> state;
    };
    using Stages=std::array<std::shared_ptr<Stage>,std::size(detail::shaders)>;
    using Tests=std::array<std::shared_ptr<Test>,4>;
    mutable std::mutex guard;
    std::atomic<uint64_t> epoch{};
    Stages compiled;
    Tests tests;
    unsigned cursor=0;
    struct Stats {
        uint64_t counts[unsigned(detail::Kind::Count)]{};
        uint64_t skipped=0,missing=0,failed=0,cold=0,nonIndexed=0,mrt=0,otherAlpha=0;
    } stats;

    bool prepare(ID3D11DeviceContext* ctx,UINT index,bool wet,const D3D11_DEPTH_STENCIL_DESC& depth,
                 uint64_t generation,std::shared_ptr<Stage>& stage,std::shared_ptr<Test>& test) noexcept try {
        Ptr<ID3D11Device> d;ctx->GetDevice(&d);
        if(!d)return false;
        {
            std::lock_guard lock(guard);
            if(epoch.load()!=generation)return false;
            if(compiled[index]&&compiled[index]->owner==d.Get())stage=compiled[index];
            for(const auto& t:tests)
                if(t&&t->owner==d.Get()&&!std::memcmp(&depth,&t->desc,sizeof(depth))){test=t;break;}
        }
        if(stage&&test)return true;
        const bool cacheStage=!stage,cacheTest=!test;
        if(cacheStage){
            stage=std::make_shared<Stage>();
            stage->owner=d.Get();
            const auto& code=detail::shaders[index];
            if(FAILED(d->CreatePixelShader(code.data,code.size,nullptr,&stage->shader)))return false;
            D3D11_BLEND_DESC desc{};
            auto& target=desc.RenderTarget[0];
            target.BlendEnable=TRUE;
            target.SrcBlend=wet?D3D11_BLEND_DEST_COLOR:D3D11_BLEND_ZERO;
            target.DestBlend=wet?D3D11_BLEND_ONE:D3D11_BLEND_SRC_COLOR;
            target.BlendOp=D3D11_BLEND_OP_ADD;
            target.SrcBlendAlpha=D3D11_BLEND_ZERO;
            target.DestBlendAlpha=D3D11_BLEND_ONE;
            target.BlendOpAlpha=D3D11_BLEND_OP_ADD;
            target.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_RED;
            if(FAILED(d->CreateBlendState(&desc,&stage->blend)))return false;
        }
        if(cacheTest){
            test=std::make_shared<Test>();
            test->owner=d.Get();test->desc=depth;
            if(FAILED(d->CreateDepthStencilState(&depth,&test->state)))return false;
        }
        std::shared_ptr<Stage> oldStage;
        std::shared_ptr<Test> oldTest;
        {
            std::lock_guard lock(guard);
            if(epoch.load()!=generation)return false;
            if(cacheStage&&(!compiled[index]||compiled[index]->owner!=d.Get())){
                oldStage.swap(compiled[index]);
                compiled[index]=stage;
            }
            if(cacheTest){
                auto& slot=tests[cursor++%tests.size()];
                oldTest.swap(slot);
                slot=test;
            }
        }
        return true;
    } catch(...) {return false;}
public:
    void draw(ID3D11DeviceContext* ctx,UINT vs,UINT ps,UINT n,UINT instances,UINT first,INT base,UINT start,
              ID3D11RenderTargetView* target,UINT w,UINT h,bool indexed=true,bool withPCF=false,
              ID3D11RenderTargetView* lighting=nullptr,ID3D11RenderTargetView* room=nullptr) noexcept {
        const auto* p=detail::lookup(vs,ps);
        if(!p||!ctx||!n||!instances)return;
        const auto generation=epoch.load();
        const auto reject=[&](uint64_t Stats::* counter){
            std::lock_guard lock(guard);
            if(epoch.load()==generation)++(stats.*counter);
        };
        if(!target||!w||!h){reject(&Stats::cold);return;}
        const bool floor=detail::full(p->kind);
        const bool wet=p->kind==detail::Kind::Puddle;
        if(wet&&(!indexed||n!=6||instances!=1)){reject(&Stats::otherAlpha);return;}
        if(!floor)lighting=nullptr;
        detail::Saved saved;
        if(!saved.get(ctx,w,h,floor,wet)){reject(wet?&Stats::otherAlpha:&Stats::skipped);return;}
        if(!detail::inputs(ctx,*p,withPCF)){reject(wet?&Stats::otherAlpha:&Stats::missing);return;}
        const UINT index=withPCF?p->pcf:p->regular;
        std::shared_ptr<Stage> stage;
        std::shared_ptr<Test> test;
        if(!prepare(ctx,index,wet,saved.depth,generation,stage,test)){reject(&Stats::failed);return;}
        if(epoch.load()!=generation)return;
        // target, lighting and room are the current frame's single-sample RTVs
        // owned by MaterialCapture. targetFor() already excludes OM UAV1.
        ID3D11RenderTargetView* outputs[]={target,lighting,room};
        const UINT slots=!lighting?1u:room?3u:2u;
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(slots,outputs,saved.z.Get(),slots,
            D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetDepthStencilState(test->state.Get(),saved.stencil);
        ctx->OMSetBlendState(floor?nullptr:stage->blend.Get(),nullptr,saved.mask);
        ctx->PSSetShader(stage->shader.Get(),nullptr,0);
        if(indexed){
            if(instances==1&&!start)ctx->DrawIndexed(n,first,base);
            else ctx->DrawIndexedInstanced(n,instances,first,base,start);
        } else {
            if(instances==1&&!start)ctx->Draw(n,first);
            else ctx->DrawInstanced(n,instances,first,start);
        }
        saved.restore(ctx);
        {
            std::lock_guard lock(guard);
            if(epoch.load()!=generation)return;
            ++stats.counts[unsigned(p->kind)];
            if(lighting)++stats.mrt;
            if(!indexed)++stats.nonIndexed;
        }
    }
    void report(FILE* fp) const noexcept {
        Stats snapshot;
        {
            std::lock_guard lock(guard);
            snapshot=stats;
        }
        const auto& counts=snapshot.counts;
        if(fp)std::fprintf(fp,"layers dust=%llu burn=%llu leaf=%llu rug=%llu snowModel=%llu dry=%llu rain=%llu snowFloor=%llu "
            "puddle=%llu decal=%llu otherAlpha=%llu nonIndexed=%llu mrt=%llu cold=%llu skip=%llu missing=%llu errors=%llu\n",
            counts[0],counts[1],counts[2],counts[3],counts[4],counts[5],counts[6],counts[7],counts[8],counts[9],snapshot.otherAlpha,
            snapshot.nonIndexed,snapshot.mrt,snapshot.cold,snapshot.skipped,
            snapshot.missing,snapshot.failed);
    }
    void reset() noexcept {
        Stages previous;
        Tests oldTests;
        {
            std::lock_guard lock(guard);
            ++epoch;
            previous.swap(compiled);
            oldTests.swap(tests);
            cursor=0;
            stats={};
        }
    }
};
} // namespace ts4dxr::layers
