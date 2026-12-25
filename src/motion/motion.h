#pragma once

// Immediate-only, call in a clean D3D11 state before NGX. No swap-chain refs.
#include "../frame/camera.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <generated/motion_baked.h>

namespace ts4motion {
using Microsoft::WRL::ComPtr;

struct Output {
    bool valid=false, reset=true, reversed=false;
    // Borrowed until the next prepare or clear.
    ID3D11Texture2D *depth=nullptr, *mv=nullptr;
    ID3D11ShaderResourceView *depthSRV=nullptr, *mvSRV=nullptr;
    UINT width=0, height=0;
};
namespace detail {
struct alignas(16) Params {
    float x[4], y[4], w[4];     // prev clip x,y,w from NDC.xy, z-A, 1
    float raster[4];             // width, height, geometry jitter x/y (px)
    float depth[4];              // A, B/(B+wallBias), clear, wall depth tolerance
    UINT flags[4];               // camera history, walls, poses, fixed camera
};

// The projection has z = A + B/w. Centering z on the CPU before converting
// the reprojection coefficients to float avoids subtracting two large
// terms for objects in the middle and far distance, especially on pans.
inline bool projection(const float *c, double& a, double& b) {
    double zz=0.,ww=0.,zw=0.;
    for(int k=0;k<3;++k) {
        zz+=double(c[28+k])*c[28+k]; ww+=double(c[32+k])*c[32+k]; zw+=double(c[28+k])*c[32+k];
    }
    if(ww<.95 || zz*ww-zw*zw>1.e-10) return false;
    a=zw/ww; b=double(c[31])-a*c[35];
    return std::abs(b)>0.001 && std::abs(a)<2.;
}
inline bool cut(const float *p,const float *c) {
    double dist2=0., dp=0., ux=0., vx=0., uy=0., vy=0.;
    for(int i=0;i<3;i++) {
        const double d=double(p[i])-c[i];
        dist2+=d*d;
        dp+=double(p[32+i])*c[32+i];
        ux+=double(p[20+i])*p[20+i]; vx+=double(c[20+i])*c[20+i];
        uy+=double(p[24+i])*p[24+i]; vy+=double(c[24+i])*c[24+i];
    }
    return dist2>25. || dp<.8 || ux>1.5*vx || vx>1.5*ux ||
        uy>1.5*vy || vy>1.5*uy || ((p[31]>0)!=(c[31]>0)) ||
        std::abs(p[31]-c[31])>.1f*std::abs(p[31]);
}
inline bool transform(const float *p, const float *c, Params& data) {
    // Solve against the same relative matrix as frame/camera.h, but keep
    // double precision through the change of depth origin.
    double r[4][7]{};
    const int row[3]={0,1,3};
    for(int i=0;i<4;i++) {
        for(int j=0;j<4;j++) r[i][j]=c[20+j*4+i];
        for(int j=0;j<3;j++) r[i][4+j]=p[20+row[j]*4+i];
    }
    for(int k=0;k<3;k++) for(int j=4;j<7;j++)
        r[3][j]+=r[k][j]*(double(c[k])-p[k]);
    for(int i=0;i<4;i++) {
        int pivot=i;
        for(int j=i+1;j<4;j++) if(std::abs(r[j][i])>std::abs(r[pivot][i])) pivot=j;
        const double d=r[pivot][i];
        if(!(std::abs(d)>1e-10)) return false;
        for(int k=i;k<7;k++){
            const double t=r[pivot][k];
            r[pivot][k]=r[i][k]; r[i][k]=t/d;
        }
        for(int j=0;j<4;++j) if(i!=j){
            const double q=r[j][i];
            for(int k=i;k<7;k++) r[j][k]-=q*r[i][k];
        }
    }
    float* dest[]={data.x,data.y,data.w};
    for(int j=0;j<3;j++) for(int i=0;i<4;i++){
        const double n=r[i][4+j]+(i==3?r[2][4+j]*data.depth[0]:0.);
        if(!(std::abs(n)<1e9)) return false;
        dest[j][i]=float(n);
    }
    return true;
}
inline constexpr char source[]=R"(
cbuffer Params : register(b0) {
    float4 prevX, prevY, prevW, raster, zparams;
    uint4 flags;
};
Texture2D<float> raw : register(t0);
Texture2D<float> wall : register(t1);
Texture2D<float4> skin : register(t2);
RWTexture2D<float> geometric : register(u0);
RWTexture2D<float2> motion : register(u1);

// Some D3D11 R16G16 typed UAV paths truncate towards zero. Present the
// nearest representable binary16 value so either conversion mode agrees.
float2 roundHalf(float2 v) {
    uint2 bits = asuint(abs(v));
    uint2 rounded = (bits + 0xfffU + ((bits >> 13) & 1U)) & 0xffffe000U;
    float2 norm = asfloat(rounded | (asuint(v) & 0x80000000U));
    return abs(v) < 0.00006103515625 ? round(v*16777216.)/16777216. : norm;
}

[numthreads(8,8,1)]
void main(uint3 gid : SV_DispatchThreadID) {
    if (any(gid.xy >= uint2(raster.xy))) return;
    int3 at = int3(gid.xy,0);
    float z = raw.Load(at);
    float2 mv = 0;
    bool valid = (z >= 0 && z <= 1);
    if (!valid) z = zparams.z;
    bool clear = z == zparams.z;
    float dz = z-zparams.x;
    bool isWall = false;
    if(flags.y && !clear) {
        float wz = wall.Load(at);
        isWall = wz != zparams.z && abs(wz-z) <= zparams.w;
        if(isWall) dz *= zparams.y;
    }
    geometric[gid.xy]=isWall ? saturate(zparams.x+dz) : z;
    if(valid && flags.x) {
        float2 scale = raster.xy * float2(.5, -.5);
        if (!flags.w) {
            // Original projection and requested motion both exclude jitter.
            // At clear depth only camera rotation should affect the sky.
            float2 ndc = ((float2(gid.xy)+.5-raster.zw)-raster.xy*.5)/scale;
            float4 a = float4(ndc,clear ? 0 : dz,1);
            float w = dot(prevW,a);
            if(w > 1.e-5) mv = (float2(dot(prevX,a),dot(prevY,a))/w-ndc)*scale;
        }
        if(flags.z && !isWall && !clear) {
            float4 s = skin.Load(at);
            // Private pose pass stores exact 11-bit high depth and fractional
            // low depth with negative alpha. Accept legacy TS4Skin on demand.
            bool split = s.w <= -1 || s.w>1.5;
            float sz = split ? ((abs(s.w)-1)+s.z)/2048. : s.z;
            float tol = split ? (6./16777215.) : .00025;
            if((split || s.w >= .9999) && abs(sz-z)<=tol && all(isfinite(s)) &&
               all(abs(s.xy)<=2.))
                mv = s.xy*scale;
        }
        if(!all(isfinite(mv)) || any(abs(mv)>raster.xy*2.)) mv=0;
    }
    motion[gid.xy]=roundHalf(mv);
}
)";
} // detail

class Motion {
    struct Texture {
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11UnorderedAccessView> uav;
        bool allocate(ID3D11Device* device,UINT width,UINT height,DXGI_FORMAT format){
            D3D11_TEXTURE2D_DESC d{};
            d.Width=width; d.Height=height; d.Format=format;
            d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
            d.BindFlags=D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE;
            return SUCCEEDED(device->CreateTexture2D(&d,nullptr,&tex)) &&
                SUCCEEDED(device->CreateShaderResourceView(tex.Get(),nullptr,&srv)) &&
                SUCCEEDED(device->CreateUnorderedAccessView(tex.Get(),nullptr,&uav));
        }
    };
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11ComputeShader> cs_;
    ComPtr<ID3D11Buffer> constants_;
    Texture z_, mv_;
    UINT width_=0,height_=0;
    uint64_t frame_=0;
    std::array<float,72> prev_{};
    bool history_=false;
    const char* error_="";
    bool setup(ID3D11Device* device,UINT w,UINT h) {
        if(device!=device_.Get()) {
            clear();
            device_=device;
        }
        if(!cs_) {
            static_assert(garden_baked::sourceId(detail::source)==garden_baked::motionSource);
            if(FAILED(device->CreateComputeShader(garden_baked::motion,sizeof(garden_baked::motion),nullptr,&cs_))){
                error_="motion shader";return false;
            }
        }
        if(!constants_) {
            D3D11_BUFFER_DESC b{}; b.ByteWidth=sizeof(detail::Params);
            b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            if(FAILED(device->CreateBuffer(&b,nullptr,&constants_))){error_="motion constants";return false;}
        }
        if(w!=width_ || h!=height_) {
            history_=false;
            Texture z,mv;
            if(!z.allocate(device,w,h,DXGI_FORMAT_R32_FLOAT) ||
               !mv.allocate(device,w,h,DXGI_FORMAT_R16G16_FLOAT)) {
                error_="motion output";return false;
            }
            z_=std::move(z);mv_=std::move(mv);width_=w;height_=h;
        }
        return true;
    }
    static bool describe(ID3D11ShaderResourceView *view, bool skin, D3D11_TEXTURE2D_DESC& d) {
        if(!view) return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        view->GetDesc(&v);
        if(v.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D || v.Texture2D.MostDetailedMip ||
           (skin ? (v.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT && v.Format!=DXGI_FORMAT_R32G32B32A32_FLOAT)
                 : v.Format!=DXGI_FORMAT_R32_FLOAT)) return false;
        ComPtr<ID3D11Resource> res;
        ComPtr<ID3D11Texture2D> tex;
        view->GetResource(&res);
        if(!res || FAILED(res.As(&tex)))return false;
        tex->GetDesc(&d);
        return d.ArraySize==1 && d.SampleDesc.Count==1 && d.Width>0 && d.Height>0;
    }
    static bool owner(ID3D11DeviceChild* a, ID3D11DeviceChild* b) {
        ComPtr<ID3D11Device> x,y;
        a->GetDevice(&x); b->GetDevice(&y); return x==y;
    }
    Output fail(const char* message) {
        error_=message;invalidate();return {};
    }
public:
    const char* error() const { return error_; }
    void invalidate(){history_=false;}
    void clear(){*this=Motion{};}
    Output prepare(ID3D11DeviceContext* ctx,uint64_t frame,const float *curr,
                   ID3D11ShaderResourceView* raw,float jitterX=0,float jitterY=0,
                   bool forceReset=false,ID3D11ShaderResourceView* skin=nullptr,
                   ID3D11ShaderResourceView* wall=nullptr){
        if(!ctx || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE || !ts4_valid(curr) ||
            !(std::abs(jitterX)<=1 && std::abs(jitterY)<=1))return fail("motion input");
        D3D11_TEXTURE2D_DESC d{},t{};
        if(!describe(raw,false,d))return fail("motion depth");
        ComPtr<ID3D11Device> device; ctx->GetDevice(&device);
        if(!device || !setup(device.Get(),d.Width,d.Height))return fail(error_);
        if(!owner(raw,z_.srv.Get()) || raw==z_.srv.Get())return fail("motion depth ownership");
        auto match=[&](ID3D11ShaderResourceView* v,bool pose){
            return describe(v,pose,t) && t.Width==d.Width && t.Height==d.Height &&
                   owner(v,z_.srv.Get()) && v!=z_.srv.Get();
        };
        if(!match(wall,false))wall=nullptr;
        if(!match(skin,true))skin=nullptr;
        detail::Params p{};
        p.raster[0]=float(d.Width);p.raster[1]=float(d.Height);
        p.raster[2]=jitterX;p.raster[3]=jitterY;
        double a=0,b=0;
        if(!detail::projection(curr,a,b))return fail("motion projection");
        const bool reversed=curr[31]>0;
        p.depth[0]=float(a);p.depth[1]=float(b/(b+.0001));p.depth[2]=reversed?0.f:1.f;
        p.depth[3]=2.f/16777215.f;
        const bool use=history_ && !forceReset && frame>frame_ && frame-frame_==1 &&
            !detail::cut(prev_.data(),curr) && detail::transform(prev_.data(),curr,p);
        p.flags[0]=use;p.flags[1]=wall!=nullptr;p.flags[2]=use&&skin;
        p.flags[3]=use && !std::memcmp(prev_.data(),curr,sizeof(float)*3) &&
            !std::memcmp(prev_.data()+20,curr+20,sizeof(float)*16);
        ctx->UpdateSubresource(constants_.Get(),0,nullptr,&p,0,0);
        ID3D11ShaderResourceView* inputs[]={raw,wall,skin};
        ID3D11UnorderedAccessView* outputs[]={z_.uav.Get(),mv_.uav.Get()};
        ctx->CSSetShader(cs_.Get(),nullptr,0);
        ctx->CSSetShaderResources(0,3,inputs);
        ctx->CSSetConstantBuffers(0,1,constants_.GetAddressOf());
        ctx->CSSetUnorderedAccessViews(0,2,outputs,nullptr);
        ctx->Dispatch((d.Width+7)/8,(d.Height+7)/8,1);
        ID3D11UnorderedAccessView* cleanUAV[2]{};
        ID3D11ShaderResourceView* cleanSRV[3]{};
        ID3D11Buffer* cleanCB=nullptr;
        ctx->CSSetUnorderedAccessViews(0,2,cleanUAV,nullptr);
        ctx->CSSetShaderResources(0,3,cleanSRV);
        ctx->CSSetConstantBuffers(0,1,&cleanCB);
        ctx->CSSetShader(nullptr,nullptr,0);
        std::memcpy(prev_.data(),curr,sizeof(prev_));
        history_=true; frame_=frame;error_="";
        return {true,!use,reversed,z_.tex.Get(),mv_.tex.Get(),z_.srv.Get(),mv_.srv.Get(),d.Width,d.Height};
    }
};
} // ts4motion
