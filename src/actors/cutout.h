#pragma once
// Plants, fences and facades with an opacity test. The capture
// shader reads the picture, the constants and the sampler of the game's own
// pixel program and stores 16 opacity bits per triangle, like gather/leaf.h.
#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <utility>
#include <d3d11_1.h>
#include <wrl/client.h>
#include "cutout_table.h"
namespace ts4cutout {
using Microsoft::WRL::ComPtr;
inline const Rule* find(unsigned vs,unsigned ps) noexcept {
    const auto* v=std::lower_bound(std::begin(rules),std::end(rules),std::pair{vs,ps},
        [](const Rule& a,const std::pair<unsigned,unsigned>& key){return a.vs!=key.first?a.vs<key.first:a.ps<key.second;});
    return v!=std::end(rules)&&v->vs==vs&&v->ps==ps?v:nullptr;
}
inline bool program(unsigned vs) noexcept {
    const auto* v=std::lower_bound(std::begin(rules),std::end(rules),vs,[](const Rule& a,unsigned key){return a.vs<key;});
    return v!=std::end(rules)&&v->vs==vs;
}
// Creation only. The caller stores the objects and holds no lock meanwhile.
inline bool createShader(ID3D11Device* dev,const Rule& rule,ID3D11GeometryShader** out) {
    const D3D11_SO_DECLARATION_ENTRY desc={0,"SV_Position",0,0,4,0};
    const UINT stride=16;const auto& blob=blobs[rule.layout];
    return SUCCEEDED(dev->CreateGeometryShaderWithStreamOutput(blob.data,blob.size,&desc,1,&stride,1,
       D3D11_SO_NO_RASTERIZED_STREAM,nullptr,out));
}
inline bool createRecipe(ID3D11Device* dev,const Rule& rule,ID3D11Buffer** out) {
    const auto& r=recipes[rule.recipe];
    struct {UINT form,scaleAt,limitAt,biasAt;float scale,limit,range;UINT steep;} data{
        r.form,r.scaleAt,r.limitAt,r.biasAt,r.scale,r.limit,r.range,r.steep};
    D3D11_BUFFER_DESC d{};d.ByteWidth=sizeof(data);d.Usage=D3D11_USAGE_IMMUTABLE;d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    const D3D11_SUBRESOURCE_DATA init{&data,0,0};
    return SUCCEEDED(dev->CreateBuffer(&d,&init,out));
}
// Moves nothing in the pixel stage. An occupied GS slot is left alone.
class Bindings {
    ID3D11DeviceContext* bound=nullptr;
    unsigned views=0,buffers=0;
public:
    bool bind(ID3D11DeviceContext* ctx,const Rule& rule,ID3D11Buffer* recipe) {
        if(!ctx||bound||!recipe)return false;
        const auto& r=recipes[rule.recipe];
        const unsigned nt=r.t2!=255?2u:1u,nb=3;
        ID3D11ShaderResourceView* oldView[2]{};ID3D11SamplerState* oldSampler[2]{};ID3D11Buffer* oldBuffer[3]{};
        ctx->GSGetShaderResources(0,nt,oldView);ctx->GSGetSamplers(0,nt,oldSampler);ctx->GSGetConstantBuffers(0,nb,oldBuffer);
        bool busy=false;
        for(auto* x:oldView)if(x){x->Release();busy=true;}
        for(auto* x:oldSampler)if(x){x->Release();busy=true;}
        for(auto* x:oldBuffer)if(x){x->Release();busy=true;}
        if(busy)return false;
        ComPtr<ID3D11ShaderResourceView> view[2];ComPtr<ID3D11SamplerState> sampler[2];
        for(unsigned i=0;i<nt;++i){
            ctx->PSGetShaderResources(i?r.t2:r.t,1,&view[i]);ctx->PSGetSamplers(i?r.s2:r.s,1,&sampler[i]);
            if(!view[i]||!sampler[i])return false;
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};view[i]->GetDesc(&d);
            if(d.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D||!hasAlpha(d.Format))return false;
            D3D11_SAMPLER_DESC s{};sampler[i]->GetDesc(&s);
            if(D3D11_DECODE_IS_COMPARISON_FILTER(s.Filter))return false;
        }
        ComPtr<ID3D11DeviceContext1> modern;ComPtr<ID3D11DeviceContext>(ctx).As(&modern);
        struct Range {ComPtr<ID3D11Buffer> buffer;UINT first=0,count=0;} material,weather;
        auto read=[&](UINT slot,Range& out,UINT rows){
            if(!rows)return true;
            if(modern)modern->PSGetConstantBuffers1(slot,1,&out.buffer,&out.first,&out.count);
            else ctx->PSGetConstantBuffers(slot,1,&out.buffer);
            if(!out.buffer)return false;
            D3D11_BUFFER_DESC b{};out.buffer->GetDesc(&b);
            return out.first<=b.ByteWidth/16&&b.ByteWidth/16-out.first>=rows&&(!modern||out.count>=rows);
        };
        UINT rows=0;
        for(auto x:{r.scaleAt,r.limitAt,r.biasAt})if(x!=65535)rows=(std::max)(rows,x/4u+1u);
        if(!read(0,material,rows)||!read(3,weather,r.form==1?5u:r.form==2?4u:0u))return false;
        ID3D11ShaderResourceView* v[2]={view[0].Get(),view[1].Get()};ID3D11SamplerState* s[2]={sampler[0].Get(),sampler[1].Get()};
        ctx->GSSetShaderResources(0,nt,v);ctx->GSSetSamplers(0,nt,s);
        auto send=[&](UINT slot,const Range& x){
            if(!x.buffer)return;
            if(modern&&(x.first||x.count<4096))modern->GSSetConstantBuffers1(slot,1,x.buffer.GetAddressOf(),&x.first,&x.count);
            else ctx->GSSetConstantBuffers(slot,1,x.buffer.GetAddressOf());
        };
        send(0,material);send(1,weather);
        ctx->GSSetConstantBuffers(2,1,&recipe);
        bound=ctx;views=nt;buffers=nb;
        return true;
    }
    ~Bindings() {
        if(!bound)return;
        ID3D11ShaderResourceView* v[2]{};ID3D11SamplerState* s[2]{};ID3D11Buffer* b[3]{};
        bound->GSSetShaderResources(0,views,v);bound->GSSetSamplers(0,views,s);bound->GSSetConstantBuffers(0,buffers,b);
    }
private:
    static bool hasAlpha(DXGI_FORMAT f) {
        switch(f){
            case DXGI_FORMAT_BC1_UNORM:case DXGI_FORMAT_BC1_UNORM_SRGB:case DXGI_FORMAT_BC2_UNORM:case DXGI_FORMAT_BC2_UNORM_SRGB:
            case DXGI_FORMAT_BC3_UNORM:case DXGI_FORMAT_BC3_UNORM_SRGB:case DXGI_FORMAT_BC7_UNORM:case DXGI_FORMAT_BC7_UNORM_SRGB:
            case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            case DXGI_FORMAT_B8G8R8A8_UNORM:case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:return true;
            default:return false;
        }
    }
};
} // namespace ts4cutout
