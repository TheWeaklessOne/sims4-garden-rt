#pragma once

// Off-screen, depth-only or motion-only replays. The main render/depth targets
// never receive a write from these replays. All data is owned by this module.
#include "motion.h"
#include "wind.h"
#include "gpu.h"
#include "../actors/programs.h"
#include "../frame/depth.h"
#include <d3d11_1.h>
#include <mutex>
#include <vector>
#include <unordered_map>
#include <utility>
#include <memory>

namespace ts4motion {
// Inside the jitter binding lifetime, run the replay immediately after the
// actual game draw, including early returns from replacement materials. The
// game DSV then rejects hidden triangles within a single draw as well. If the
// hook will pass through to the game, only the pre-draw fallback is available.
template<class Fn>
class ReplayAfter {
    bool deferred;
    Fn fn;
    // The game's own draw has already been submitted when the deferred call
    // runs. Losing an optional pass is fine, unwinding into the game is not.
    void run() noexcept { try {fn();} catch(...) {} }
public:
    ReplayAfter(bool after,Fn call):deferred(after),fn(std::move(call)) { if(!deferred)run(); }
    ReplayAfter(const ReplayAfter&)=delete;
    ReplayAfter& operator=(const ReplayAfter&)=delete;
    ~ReplayAfter() { if(deferred)run(); }
};

struct Snapshot {
    bool valid=false, change=true;
    std::array<float,72> cam{};
    ComPtr<ID3D11DepthStencilView> dsv;
    UINT width=0,height=0,samples=0,count=0;
    uint64_t cb2=0;
    UINT dsvWidth=0,dsvHeight=0;
};

namespace detail {
// A same-size depth replacement can be a new world. Match the DSV identity
// used by the geometry sampler and avoid retaining any game COM references.
struct ViewHistory {
    uintptr_t view=0;
    UINT width=0,height=0,samples=0,dsvWidth=0,dsvHeight=0;
    bool operator==(const ViewHistory&) const=default;
    bool observe(const Snapshot& s) {
        ViewHistory next{uintptr_t(s.dsv.Get()),s.width,s.height,s.samples,s.dsvWidth,s.dsvHeight};
        const bool changed=!next.view || *this!=next;
        *this=next;
        return changed;
    }
};

inline bool depthSize(ID3D11DepthStencilView* dsv,D3D11_TEXTURE2D_DESC& d){
    if(!dsv)return false;
    D3D11_DEPTH_STENCIL_VIEW_DESC v{};
    dsv->GetDesc(&v);
    if((v.ViewDimension!=D3D11_DSV_DIMENSION_TEXTURE2DMS &&
        (v.ViewDimension!=D3D11_DSV_DIMENSION_TEXTURE2D || v.Texture2D.MipSlice)) ||
       (v.Format!=DXGI_FORMAT_D24_UNORM_S8_UINT && v.Format!=DXGI_FORMAT_D32_FLOAT))return false;
    ComPtr<ID3D11Resource> res;
    ComPtr<ID3D11Texture2D> t;
    dsv->GetResource(&res);
    if(!res || FAILED(res.As(&t))) return false;
    t->GetDesc(&d);
    return d.ArraySize==1 && d.MipLevels==1 && d.SampleDesc.Count>0;
}

struct Crop {
    ComPtr<ID3D11Texture2D> t;
    ComPtr<ID3D11ShaderResourceView> srv;
    ID3D11ShaderResourceView* apply(ID3D11DeviceContext* ctx,ID3D11ShaderResourceView* raw,const Snapshot& snap) {
        if(!ctx || !raw || !snap.valid || !snap.width || !snap.height)return nullptr;
        ComPtr<ID3D11Resource> res;
        ComPtr<ID3D11Texture2D> src;
        raw->GetResource(&res);
        if(!res || FAILED(res.As(&src)))return nullptr;
        D3D11_TEXTURE2D_DESC d{};src->GetDesc(&d);
        if(d.Width<snap.width || d.Height<snap.height || d.SampleDesc.Count!=1 || d.ArraySize!=1 || d.MipLevels!=1)
            return nullptr;
        if(d.Width==snap.width && d.Height==snap.height)return raw;
        if(t){
            D3D11_TEXTURE2D_DESC old{};t->GetDesc(&old);
            ComPtr<ID3D11Device> a,b;
            t->GetDevice(&a);src->GetDevice(&b);
            if(old.Width!=snap.width || old.Height!=snap.height || old.Format!=d.Format || a!=b){
                srv.Reset();t.Reset();
            }
        }
        if(!t){
            ComPtr<ID3D11Device> dev;ctx->GetDevice(&dev);
            d.Width=snap.width;d.Height=snap.height;
            d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            d.CPUAccessFlags=d.MiscFlags=0;
            ComPtr<ID3D11Texture2D> dst;
            if(FAILED(dev->CreateTexture2D(&d,nullptr,&dst)) ||
               FAILED(dev->CreateShaderResourceView(dst.Get(),nullptr,&srv)))return nullptr;
            t=std::move(dst);
        }
        D3D11_BOX box{0,0,0,snap.width,snap.height,1};
        ctx->CopySubresourceRegion(t.Get(),0,0,0,0,src.Get(),0,&box);
        return srv.Get();
    }
};

inline bool wallPair(UINT vs,UINT ps) {
    switch(vs) {
    case 0x06324df5:return ps==0xa771ae3e;
    case 0x1f2ea557:return ps==0x2707a99f;
    case 0xcea485bc:return ps==0x1dc5c89e;
    case 0xd947a7a0:return ps==0xe9fb9244;
    case 0xf702609c:return ps==0xa03cea85;
    case 0x322b3b68:return ps==0xda496cb5;
    default:return false;
    }
}
inline bool skinPair(UINT vs,UINT ps) {
    return ts4actors::motionSkin(vs,ps);
}

struct Pose {
    uint64_t key=0, cb=0;
    UINT bytes=0,offset=0;
};

// Supported vertex layouts were verified against these exact VS hashes in
// the installed shader archive. POSITION1 is at v7 or v8. The extra members
// deliberately preserve all original input semantic/register assignments.
inline constexpr char poseShader[]=R"(
cbuffer Current : register(b0) { float4 rows[188]; };
cbuffer Scale : register(b1) { float4 decode; };
cbuffer Jitter : register(b12) { float4 delta; };
struct Input {
    float4 position:POSITION;
    float3 normal:NORMAL;
    float2 uv:TEXCOORD0;
    float2 uv1:TEXCOORD1;
    float4 color:COLOR1;
    uint4 indices:BLENDINDICES;
    float4 weights:BLENDWEIGHT;
#if TANGENT_LAYOUT
    float4 tangent:TANGENT;
#endif
    float4 offset:POSITION1;
    float3 normal1:NORMAL1;
};
struct Vertex {
    float4 pos:SV_POSITION;
    float4 now:TEXCOORD0;
    float4 prev:TEXCOORD1;
};
float4 bone(uint4 index,float4 w,bool history) {
    if(history) {
        float4 m=oldRows[index.y]*w.y;
        m=mad(oldRows[index.x],w.x,m);
        m=mad(oldRows[index.z],w.z,m);
        return mad(oldRows[index.w],w.w,m);
    }
    float4 m=rows[index.y]*w.y;
    m=mad(rows[index.x],w.x,m);
    m=mad(rows[index.z],w.z,m);
    return mad(rows[index.w],w.w,m);
}
float4 project(float4 p,uint4 i,float4 weights,bool history,uint off) {
    float4 q=float4(dot(p,bone(i,weights,history)),
                    dot(p,bone(i+1,weights,history)),
                    dot(p,bone(i+2,weights,history)),1);
    if(history)
        return float4(dot(q,oldRows[off+4]),dot(q,oldRows[off+5]),dot(q,oldRows[off+6]),dot(q,oldRows[off+7]));
    return float4(dot(q,rows[4]),dot(q,rows[5]),dot(q,rows[6]),dot(q,rows[7]));
}
Vertex vsMain(Input i) {
    Vertex v=(Vertex)0;
    const uint off=pickPose(rows[0],rows[1],rows[2]);
    if(!off || any(i.indices>59)) { v.pos=float4(0,0,-1,1); return v; }
    float3 raw=mad(i.position.xyz,decode.x,i.offset.xyz*decode.x);
    float4 p=float4(raw*(1./8192.),1);
    uint4 idx=i.indices*3+8;
    v.now=project(p,idx,i.weights,false,0);
    v.prev=project(p,idx+off,i.weights,true,off);
    v.pos=v.now;
    v.pos.xy+=delta.xy*v.pos.w;
    return v;
}
float4 psMain(Vertex v):SV_Target {
    if(v.prev.w<=1.e-5 || v.now.w<=1.e-5) discard;
    float2 motion=v.prev.xy/v.prev.w-v.now.xy/v.now.w;
    float z=min(v.pos.z,1.-1./16777216.)*2048.;
    return float4(motion,frac(z),-1.-floor(z));
}
)";

struct Batch {
    std::vector<gpu::Issue> shots;
    uint64_t generation=0; // private targets these draws were recorded into
    uintptr_t scene=0;
    bool wall=false, skin=false, conflict=false,actor=false;
    void set(uintptr_t id){
        if(!scene)scene=id;
        if(scene!=id)conflict=true;
    }
};
struct Saved {
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11RenderTargetView> color;
    ComPtr<ID3D11DepthStencilState> state;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11Buffer> b13;
    ComPtr<ID3D11BlendState> blend;
    FLOAT factor[4]{};
    UINT mask=~0u,stencil=0;
    D3D11_TEXTURE2D_DESC d{};
    bool reverse=false;
    bool get(ID3D11DeviceContext* ctx,ID3D11DepthStencilView* expected,bool isSkin,bool grassCutout=false){
        ID3D11RenderTargetView* target[8]{};
        ctx->OMGetRenderTargets(8,target,&dsv);
        color.Attach(target[0]);
        bool extra=false;
        for(int i=1;i<8;i++)if(target[i]){target[i]->Release();extra=true;}
        if(extra||!color||!dsv||dsv.Get()!=expected||!depthSize(expected,d))return false;
        if(isSkin && d.SampleDesc.Count!=1)return false;
        D3D11_VIEWPORT vp{};
        UINT n=1;
        ctx->RSGetViewports(&n,&vp);
        if(n!=1 || vp.TopLeftX!=0 || vp.TopLeftY!=0 || vp.MinDepth!=0 || vp.MaxDepth!=1 ||
           !(vp.Width>0 && vp.Height>0 && vp.Width<=d.Width && vp.Height<=d.Height))return false;
        D3D11_PRIMITIVE_TOPOLOGY topology{};
        ctx->IAGetPrimitiveTopology(&topology);
        if(topology!=D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)return false;
        ComPtr<ID3D11GeometryShader> gs;
        ComPtr<ID3D11HullShader> hs;
        ComPtr<ID3D11DomainShader> ds;
        ctx->GSGetShader(&gs,nullptr,nullptr);
        ctx->HSGetShader(&hs,nullptr,nullptr);
        ctx->DSGetShader(&ds,nullptr,nullptr);
        if(gs||hs||ds)return false;
        UINT vcls=0,pcls=0;
        ctx->VSGetShader(&vs,nullptr,&vcls);
        ctx->PSGetShader(&ps,nullptr,&pcls);
        if(!vs||!ps||vcls||pcls)return false;
        ctx->OMGetDepthStencilState(&state,&stencil);
        if(state){
            D3D11_DEPTH_STENCIL_DESC depth{}; state->GetDesc(&depth);
            if(!depth.DepthEnable || depth.DepthWriteMask!=D3D11_DEPTH_WRITE_MASK_ALL)return false;
            reverse=depth.DepthFunc==D3D11_COMPARISON_GREATER_EQUAL || depth.DepthFunc==D3D11_COMPARISON_GREATER;
            if(!reverse && depth.DepthFunc!=D3D11_COMPARISON_LESS && depth.DepthFunc!=D3D11_COMPARISON_LESS_EQUAL)
                return false;
        }
        ctx->OMGetBlendState(&blend,factor,&mask);
        if(blend) {
            D3D11_BLEND_DESC bs{}; blend->GetDesc(&bs);
            // MSAA off in TS4: the grass fringe pass blends RGB, discards
            // texels and still writes the DSV. Only allow its exact post-test.
            if(bs.AlphaToCoverageEnable || (bs.RenderTarget[0].BlendEnable &&
               !(grassCutout && state && bs.RenderTarget[0].RenderTargetWriteMask==7)))return false;
        }
        return true;
    }
    void restore(ID3D11DeviceContext* ctx,bool isSkin){
        if(isSkin){
            ctx->VSSetShader(vs.Get(),nullptr,0);
            ID3D11Buffer* prior[2]={nullptr,b13.Get()};
            ctx->VSSetConstantBuffers(12,2,prior);
        }
        ctx->PSSetShader(ps.Get(),nullptr,0);
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,color.GetAddressOf(),dsv.Get(),
            1,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetDepthStencilState(state.Get(),stencil);
        ctx->OMSetBlendState(blend.Get(),factor,mask);
    }
};
} // detail
} // ts4motion
