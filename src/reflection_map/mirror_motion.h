#pragma once
#include "../motion/motion.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <generated/motion_baked.h>

// The mirror of the game ends with a quad that writes its own plane into the
// depth buffer. Motion computed from that depth is the motion of the glass.
// What is seen in it lies behind the glass, so on a moving camera DLAA looked
// up the reflected world in the wrong place.
//
// Right before the closing quad the depth buffer still holds the reflected
// world. The same quad is drawn once more into a private target and keeps the
// inverse distance of the reflected image and the depth of the plane. Later
// the pixels where that plane is really visible get the motion of the image.
// A static world in a flat mirror is itself a static world behind the glass.
namespace ts4mirror {
using Microsoft::WRL::ComPtr;
namespace detail {
// b4 is the reflected camera, b2 of the game at a draw inside the mirror.
// Its depth row belongs to an oblique projection, so distance is solved from
// the full matrix. q = Minv * clip, and q.w = 1 gives 1/w for this pixel.
inline constexpr char capture[] = R"(
cbuffer Reflected : register(b4) { float4 cam[18]; };
cbuffer Jitter : register(b13) { float4 offset; };
cbuffer Size : register(b5) { float4 size; };
Texture2D<float> depth : register(t0);
float2 main(float4 p : SV_Position) : SV_Target {
    float z = depth.Load(int3(p.xy,0));
    if (z >= 1) return float2(0,p.z);
    float2 ndc = p.xy*size.xy*float2(2,-2)+float2(-1,1)-offset.xy;
    float3 a=cam[5].xyz, b=cam[6].xyz, c=cam[7].xyz, d=cam[8].xyz;
    float3 bd=cross(b,d);
    float det=dot(a,bd), far=cam[7].w;
    if (abs(det)<1e-9 || abs(far)<1e-9) return float2(-1,p.z);
    float3 v=-c/far;
    float inverse=dot(v,bd)/det*ndc.x+dot(v,cross(d,a))/det*ndc.y+z/far+dot(v,cross(a,b))/det;
    return float2(inverse>0 && inverse<100 ? inverse : -1,p.z);
}
)";
struct alignas(16) Params {
    float x[4],y[4],w[4],raster[4],lens[4];
};
inline constexpr char source[] = R"(
cbuffer Params : register(b0) { float4 prevX,prevY,prevW,raster,lens; };
Texture2D<float2> image : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<float2> base : register(t2);
RWTexture2D<float2> motion : register(u0);
float2 roundHalf(float2 v) {
    uint2 bits = asuint(abs(v));
    uint2 rounded = (bits + 0xfffU + ((bits >> 13) & 1U)) & 0xffffe000U;
    float2 norm = asfloat(rounded | (asuint(v) & 0x80000000U));
    return abs(v) < 0.00006103515625 ? round(v*16777216.)/16777216. : norm;
}
[numthreads(8,8,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= uint2(raster.xy))) return;
    int3 at=int3(id.xy,0);
    float2 mv=base.Load(at),i=image.Load(at);
    // The plane has to be what is on the screen. Anything in front of the
    // mirror keeps its own motion.
    if (i.x>=0 && i.y>=0 && abs(i.y-depth.Load(at))<=lens.y) {
        float2 scale=raster.xy*float2(.5,-.5);
        float2 ndc=((float2(id.xy)+.5-raster.zw)-raster.xy*.5)/scale;
        float4 a=float4(ndc,i.x*lens.x,1);
        float w=dot(prevW,a);
        if (w>1e-5) {
            float2 v=(float2(dot(prevX,a),dot(prevY,a))/w-ndc)*scale;
            if (all(isfinite(v)) && all(abs(v)<=raster.xy*2)) mv=roundHalf(v);
        }
    }
    motion[id.xy]=mv;
}
)";
}

class Motion {
    struct Set {
        UINT w=0,h=0;
        ComPtr<ID3D11Texture2D> z,image,output;
        ComPtr<ID3D11ShaderResourceView> depth,view;
        ComPtr<ID3D11RenderTargetView> target;
        ComPtr<ID3D11UnorderedAccessView> write;
        ComPtr<ID3D11Buffer> camera,size,params;
        ComPtr<ID3D11PixelShader> ps;
        ComPtr<ID3D11ComputeShader> cs;
        ComPtr<ID3D11DepthStencilState> state;
    };
    using SetPtr=std::shared_ptr<Set>;
    std::atomic<SetPtr> current;
    std::mutex mx; // guards cameras, no D3D11 call is made under it
    std::unordered_map<const void*,bool> cameras;
    std::atomic_bool enabled{};
    std::atomic<uint64_t> frame{},seen{};
    std::atomic_uint captured{},skipped{};
    unsigned passes=0,errors=0;
    std::array<float,72> previous{};
    uint64_t last=0,retry=0;
    bool ready=false;

    static HRESULT compile(const char* text,size_t size,const char* target,ComPtr<ID3DBlob>& out) {
        return D3DCompile(text,size,"mirror-motion",nullptr,nullptr,"main",target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&out,nullptr);
    }
    static SetPtr build(ID3D11Device* d,UINT w,UINT h) {
        auto s=std::make_shared<Set>();
        s->w=w;s->h=h;
        static_assert(garden_baked::sourceId(detail::source)==garden_baked::mirrorMotionSource);
        static_assert(garden_baked::sourceId(detail::capture)==garden_baked::mirrorImageSource);
        if (FAILED(d->CreateComputeShader(garden_baked::mirrorMotion,sizeof(garden_baked::mirrorMotion),nullptr,&s->cs)) ||
            FAILED(d->CreatePixelShader(garden_baked::mirrorImage,sizeof(garden_baked::mirrorImage),nullptr,&s->ps))) return {};
        D3D11_TEXTURE2D_DESC t{};
        t.Width=w;t.Height=h;t.MipLevels=t.ArraySize=t.SampleDesc.Count=1;
        t.Format=DXGI_FORMAT_R24G8_TYPELESS;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format=DXGI_FORMAT_R24_UNORM_X8_TYPELESS;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&s->z)) || FAILED(d->CreateShaderResourceView(s->z.Get(),&v,&s->depth))) return {};
        t.Format=DXGI_FORMAT_R32G32_FLOAT;t.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&s->image)) || FAILED(d->CreateRenderTargetView(s->image.Get(),nullptr,&s->target)) ||
            FAILED(d->CreateShaderResourceView(s->image.Get(),nullptr,&s->view))) return {};
        t.Format=DXGI_FORMAT_R16G16_FLOAT;t.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&s->output)) ||
            FAILED(d->CreateUnorderedAccessView(s->output.Get(),nullptr,&s->write))) return {};
        D3D11_BUFFER_DESC b{};b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        b.ByteWidth=288;
        if (FAILED(d->CreateBuffer(&b,nullptr,&s->camera))) return {};
        b.ByteWidth=sizeof(detail::Params);
        if (FAILED(d->CreateBuffer(&b,nullptr,&s->params))) return {};
        b.ByteWidth=16;
        const float inverse[4]={1.f/float(w),1.f/float(h),0,0};
        D3D11_SUBRESOURCE_DATA data{inverse,0,0};
        if (FAILED(d->CreateBuffer(&b,&data,&s->size))) return {};
        D3D11_DEPTH_STENCIL_DESC off{};
        off.DepthFunc=D3D11_COMPARISON_ALWAYS;
        off.FrontFace=off.BackFace={D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_COMPARISON_ALWAYS};
        if (FAILED(d->CreateDepthStencilState(&off,&s->state))) return {};
        return s;
    }
public:
    // Before a draw inside the mirror. The reflected camera is copied on the
    // context itself, its buffer is rewritten for every view of the frame.
    void inside(const void* key,ID3D11DeviceContext* c) {
        if (!enabled.load(std::memory_order_acquire)) return;
        auto s=current.load();
        if (!s) return;
        {std::lock_guard lock(mx);if (auto it=cameras.find(key);it!=cameras.end() && it->second) return;}
        ComPtr<ID3D11Buffer> cb;
        c->VSGetConstantBuffers(2,1,&cb);
        if (!cb) return;
        D3D11_BUFFER_DESC d{};
        cb->GetDesc(&d);
        if (d.ByteWidth!=288) return;
        c->CopyResource(s->camera.Get(),cb.Get());
        std::lock_guard lock(mx);
        cameras[key]=true;
    }
    // Before the closing quad, with its shifted vertex shader bound.
    template<class Draw> void close(const void* key,ID3D11DeviceContext* c,ID3D11Buffer* jitter,Draw draw) {
        if (!enabled.load(std::memory_order_acquire)) return;
        bool known=false;
        {std::lock_guard lock(mx);if (auto it=cameras.find(key);it!=cameras.end()) {known=it->second;it->second=false;}}
        auto s=current.load();
        ID3D11RenderTargetView* rt[8]{};
        ComPtr<ID3D11DepthStencilView> z;
        c->OMGetRenderTargets(8,rt,&z);
        ComPtr<ID3D11Resource> r;ComPtr<ID3D11Texture2D> t;
        D3D11_TEXTURE2D_DESC d{};
        if (z) z->GetResource(&r);
        if (r && SUCCEEDED(r.As(&t))) t->GetDesc(&d);
        if (!known || !s || !jitter || d.Width!=s->w || d.Height!=s->h || d.SampleDesc.Count!=1 || d.ArraySize!=1 || d.MipLevels!=1 ||
            (d.Format!=DXGI_FORMAT_D24_UNORM_S8_UINT && d.Format!=DXGI_FORMAT_R24G8_TYPELESS)) {
            ++skipped;
        } else {
            c->CopyResource(s->z.Get(),t.Get());
            ComPtr<ID3D11PixelShader> ps;ComPtr<ID3D11ShaderResourceView> srv;
            ComPtr<ID3D11Buffer> b4,b5,b13;ComPtr<ID3D11BlendState> blend;ComPtr<ID3D11DepthStencilState> depth;
            float factor[4]{};UINT mask=0,ref=0;
            c->PSGetShader(&ps,nullptr,nullptr);c->PSGetShaderResources(0,1,&srv);
            c->PSGetConstantBuffers(4,1,&b4);c->PSGetConstantBuffers(5,1,&b5);c->PSGetConstantBuffers(13,1,&b13);
            c->OMGetBlendState(&blend,factor,&mask);c->OMGetDepthStencilState(&depth,&ref);
            c->OMSetRenderTargets(1,s->target.GetAddressOf(),nullptr);
            c->OMSetBlendState(nullptr,nullptr,~0u);c->OMSetDepthStencilState(s->state.Get(),0);
            c->PSSetShader(s->ps.Get(),nullptr,0);c->PSSetShaderResources(0,1,s->depth.GetAddressOf());
            c->PSSetConstantBuffers(4,1,s->camera.GetAddressOf());c->PSSetConstantBuffers(5,1,s->size.GetAddressOf());
            c->PSSetConstantBuffers(13,1,&jitter);
            draw();
            c->PSSetShaderResources(0,1,srv.GetAddressOf());c->PSSetShader(ps.Get(),nullptr,0);
            c->PSSetConstantBuffers(4,1,b4.GetAddressOf());c->PSSetConstantBuffers(5,1,b5.GetAddressOf());
            c->PSSetConstantBuffers(13,1,b13.GetAddressOf());
            c->OMSetBlendState(blend.Get(),factor,mask);c->OMSetDepthStencilState(depth.Get(),ref);
            c->OMSetRenderTargets(8,rt,z.Get());
            ++captured;seen=frame.load();
        }
        for (auto* v:rt) if (v) v->Release();
    }
    void reset(const void* key) {std::lock_guard lock(mx);cameras.erase(key);}
    // On the immediate context, after the motion of the frame is known. Returns
    // the motion to use, the given one when no mirror was recorded lately.
    ID3D11Texture2D* apply(ID3D11DeviceContext* c,uint64_t f,const float* camera,float jx,float jy,
                           const ts4motion::Output& m,ID3D11Texture2D* base) {
        auto s=current.load();
        const bool pair=ready && f==last+1 && m.valid && !m.reset && !ts4motion::detail::cut(previous.data(),camera);
        auto* result=base;
        double a=0,b=0;
        ts4motion::detail::Params p{};
        if (enabled && s && pair && base && s->w==m.width && s->h==m.height && f<=seen.load()+3 &&
            std::memcmp(previous.data(),camera,sizeof(float)*3) | std::memcmp(previous.data()+20,camera+20,sizeof(float)*16) &&
            ts4motion::detail::projection(camera,a,b)) {
            p.depth[0]=float(a);
            ComPtr<ID3D11Device> d;
            base->GetDevice(&d);
            ComPtr<ID3D11ShaderResourceView> from;
            if (ts4motion::detail::transform(previous.data(),camera,p) && SUCCEEDED(d->CreateShaderResourceView(base,nullptr,&from))) {
                detail::Params q{};
                std::memcpy(q.x,p.x,sizeof(q.x));std::memcpy(q.y,p.y,sizeof(q.y));std::memcpy(q.w,p.w,sizeof(q.w));
                q.raster[0]=float(s->w);q.raster[1]=float(s->h);q.raster[2]=jx;q.raster[3]=jy;
                q.lens[0]=float(b);q.lens[1]=4.f/16777215.f;
                c->UpdateSubresource(s->params.Get(),0,nullptr,&q,0,0);
                ID3D11ShaderResourceView* in[]={s->view.Get(),m.depthSRV,from.Get()};
                c->CSSetShader(s->cs.Get(),nullptr,0);c->CSSetShaderResources(0,3,in);
                c->CSSetConstantBuffers(0,1,s->params.GetAddressOf());c->CSSetUnorderedAccessViews(0,1,s->write.GetAddressOf(),nullptr);
                c->Dispatch((s->w+7)/8,(s->h+7)/8,1);
                ID3D11UnorderedAccessView* u=nullptr;ID3D11ShaderResourceView* none[3]{};ID3D11Buffer* n=nullptr;
                c->CSSetUnorderedAccessViews(0,1,&u,nullptr);c->CSSetShaderResources(0,3,none);c->CSSetConstantBuffers(0,1,&n);c->CSSetShader(nullptr,nullptr,0);
                result=s->output.Get();++passes;
            } else ++errors;
        }
        std::memcpy(previous.data(),camera,sizeof(previous));last=f;ready=m.valid;
        return result;
    }
    // After the frame. Allocates only once a mirror has been seen.
    void present(ID3D11DeviceContext* c,uint64_t f,bool on,bool mirrors,UINT w,UINT h) {
        frame=f;
        auto s=current.load();
        if (!on) {enabled=false;if (s) current.store({});ready=false;return;}
        if (mirrors && w && h && (!s || s->w!=w || s->h!=h) && f>=retry) {
            ComPtr<ID3D11Device> d;
            c->GetDevice(&d);
            s=build(d.Get(),w,h);
            if (!s) {++errors;retry=f+600;}
            current.store(s);seen=0;
        }
        if (s && f<=seen.load()+3) {
            const float none[4]={-1,-1,0,0};
            c->ClearRenderTargetView(s->target.Get(),none);
        }
        enabled.store(s!=nullptr,std::memory_order_release);
    }
    void clear() {
        enabled=false;current.store({});ready=false;seen=0;retry=0;
        std::lock_guard lock(mx);cameras.clear();
    }
    void report(FILE* f) {
        std::fprintf(f,"mirrorMotion enabled=%d captured=%u skipped=%u passes=%u errors=%u\n",
            int(enabled.load()),captured.load(),skipped.load(),passes,errors);
    }
};
} // namespace ts4mirror
