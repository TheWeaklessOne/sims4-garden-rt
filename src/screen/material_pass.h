#pragma once
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstring>
#include "material_event.h"
#include <generated/motion_baked.h>

namespace ts4screen {
// All SRVs are borrowed from the current reconstruction callback. They are
// consumed before returning to the game. Store only the unlit RGBA8 guide.
struct MaterialInputs {
    ID3D11ShaderResourceView* lit{};
    ID3D11ShaderResourceView* current{};
    ID3D11ShaderResourceView* velocity{};
    ID3D11ShaderResourceView* depth{};
    ID3D11ShaderResourceView* glass{};
    ID3D11ShaderResourceView* hydro{};
    std::array<float,19> view{}; // eye and unjittered view-projection
    uint64_t epoch{};
    float x{},y{},a{},b{};
    bool cut{};
};
namespace detail {
class MaterialPass {
    template<class T> using Ref=Microsoft::WRL::ComPtr<T>;
    struct Params {
        UINT width,height,outWidth,outHeight;
        float x,y,oldX,oldY,a,b;
        UINT glass,hydro;
    };
    static_assert(sizeof(Params)==48);
    Ref<ID3D11PixelShader> ps_;
    Ref<ID3D11Buffer> constants_;
    Ref<ID3D11SamplerState> filter_;
    Ref<ID3D11Texture2D> history_;
    Ref<ID3D11ShaderResourceView> previous_;
    std::array<float,19> view_{};
    uint64_t last_{},epoch_{};
    UINT width_{},height_{},ow_{},oh_{},layers_{};
    float x_{},y_{};
    uint64_t failureFrame_{};
    UINT failureW_{},failureH_{};
    bool primed_{},copy_{};
    void discard() {
        history_.Reset();previous_.Reset();ps_.Reset();constants_.Reset();filter_.Reset();
        width_=height_=0;primed_=copy_=false;last_=0;
    }
    bool setup(ID3D11Device* d,UINT w,UINT h) {
        if(!ps_){
            static_assert(garden_baked::sourceId(materialEventPS)==garden_baked::materialEventSource);
            if(FAILED(d->CreatePixelShader(garden_baked::materialEvent,
                 sizeof(garden_baked::materialEvent),nullptr,&ps_)))return false;
            D3D11_BUFFER_DESC cb{};cb.ByteWidth=sizeof(Params);cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            if(FAILED(d->CreateBuffer(&cb,nullptr,&constants_)))return false;
            D3D11_SAMPLER_DESC f{};f.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            f.AddressU=f.AddressV=f.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
            f.MaxAnisotropy=1;f.ComparisonFunc=D3D11_COMPARISON_NEVER;
            if(FAILED(d->CreateSamplerState(&f,&filter_)))return false;
        }
        if(history_&&w==width_&&h==height_)return true;
        primed_=false;previous_.Reset();history_.Reset();
        D3D11_TEXTURE2D_DESC t{};
        t.Width=w;t.Height=h;t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
        t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        if(FAILED(d->CreateTexture2D(&t,nullptr,&history_)) ||
           FAILED(d->CreateShaderResourceView(history_.Get(),nullptr,&previous_)))return false;
        width_=w;height_=h;
        return true;
    }
public:
    uint64_t draws{},seeds{},errors{},moving{};
    // Only the second draw (FP16 to game RGB) can select this shader. Failure
    // of an optional resource leaves the stock compositing path available.
    ID3D11PixelShader* begin(ID3D11Device* d,ID3D11DeviceContext* ctx,
                           const MaterialInputs& g, uint64_t frame,
                           UINT w,UINT h,UINT ow,UINT oh) {
        copy_=false;
        if(!g.current||!g.lit||!g.velocity||!g.depth||!g.epoch) {
            primed_=false;last_=0;return nullptr;
        }
        // A transient allocation failure must not permanently drop the pass.
        // A smaller raster is cheaper; otherwise wait before trying again.
        if(failureW_ && frame>=failureFrame_ && frame-failureFrame_<180 &&
           uint64_t(w)*h>=uint64_t(failureW_)*failureH_)return nullptr;
        if(!setup(d,w,h)){
            ++errors;discard();failureFrame_=frame;failureW_=w;failureH_=h;return nullptr;
        }
        failureW_=failureH_=0;
        UINT layers=unsigned(g.glass!=nullptr)|unsigned(g.hydro!=nullptr)<<1;
        bool adjacent=last_&&frame>last_&&frame-last_==1&&epoch_==g.epoch&&!g.cut&&
                      ow==ow_&&oh==oh_&&layers==layers_;
        bool moved=adjacent&&view_!=g.view;
        bool apply=adjacent&&primed_&&!moved;
        const Params p{w,h,ow,oh,g.x,g.y,x_,y_,g.a,g.b,UINT(g.glass!=nullptr),UINT(g.hydro!=nullptr)};
        // A sweep needs no guide copies. The first still frame after a sweep
        // is a seed; no cross-angle sample can pair with it.
        last_=frame;epoch_=g.epoch;view_=g.view;x_=g.x;y_=g.y;ow_=ow;oh_=oh;layers_=layers;
        primed_=false;
        if(moved){++moving;return nullptr;}
        copy_=true;
        if(!apply)return nullptr;
        ID3D11ShaderResourceView* input[]={g.lit,g.current,previous_.Get(),g.velocity,g.depth,g.glass,g.hydro};
        ctx->UpdateSubresource(constants_.Get(),0,nullptr,&p,0,0);
        ctx->PSSetConstantBuffers(0,1,constants_.GetAddressOf());
        ctx->PSSetSamplers(0,1,filter_.GetAddressOf());
        ctx->PSSetShaderResources(1,7,input);
        return ps_.Get();
    }
    void end(ID3D11DeviceContext* ctx,const MaterialInputs& g,bool applied) {
        if(applied) {
            ID3D11ShaderResourceView* nulls[7]{};
            ctx->PSSetShaderResources(1,7,nulls);
            ++draws;
        }
        if(!copy_)return;
        // g.current is the cropped shared DX11/12 signal, in COMMON and
        // ordered on this very context after the DXR producer's fence.
        Ref<ID3D11Resource> src;
        g.current->GetResource(src.GetAddressOf());
        if(!src){++errors;return;}
        ctx->CopyResource(history_.Get(),src.Get());
        ++seeds;primed_=true;
    }
};
}
}
