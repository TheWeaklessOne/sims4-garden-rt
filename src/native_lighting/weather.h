#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>

namespace ts4dxr::native {
struct WeatherProgram {
    UINT vs,ps,materialTex,materialSam,lightingTex,lightingSam,optionalTex,b3Rows,b0Rows,materialRows;
    bool road;
};
#include "weather_data.h"

inline const WeatherProgram* weatherProgram(UINT vs,UINT ps) noexcept {
    for (const auto& w:weatherPrograms)
        if (w.vs==vs && w.ps==ps) return &w;
    return nullptr;
}

inline bool weatherViews(ID3D11DeviceContext* ctx,UINT tex,UINT sam,UINT optional) noexcept {
    ID3D11ShaderResourceView* t[16]{};
    ID3D11SamplerState* s[16]{};
    UINT n=0;
    for (UINT bits=tex|sam;bits;bits>>=1) ++n;
    if (!n) return true;
    if (n>16) return false;
    ctx->PSGetShaderResources(0,n,t);
    ctx->PSGetSamplers(0,n,s);
    bool ok=true;
    for (UINT i=0;i<n;++i) {
        const auto bit=1u<<i;
        if (tex&bit) {
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
            if (t[i]) t[i]->GetDesc(&d);
            if (d.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D&&
                (t[i]||!(optional&bit))) ok=false;
        }
        if (sam&bit) {
            D3D11_SAMPLER_DESC d{};
            if (s[i]) s[i]->GetDesc(&d);
            if (!s[i]||bool(D3D11_DECODE_IS_COMPARISON_FILTER(d.Filter))!=(i==5)) ok=false;
        }
        if (s[i]) s[i]->Release();
        if (t[i]) t[i]->Release();
    }
    return ok;
}

inline bool weatherConstants(ID3D11DeviceContext* ctx,ID3D11DeviceContext1* modern,UINT slot,UINT required) noexcept {
    Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
    UINT start=0,rows=0;
    if (modern) modern->PSGetConstantBuffers1(slot,1,&buffer,&start,&rows);
    else ctx->PSGetConstantBuffers(slot,1,&buffer);
    if (!buffer||(modern&&required>rows)) return false;
    D3D11_BUFFER_DESC b{};buffer->GetDesc(&b);
    return start<=b.ByteWidth/16u && required<=b.ByteWidth/16u-start;
}

inline bool weatherInputs(ID3D11DeviceContext* ctx,UINT vs,UINT ps,bool pcf) noexcept {
    const auto* w=weatherProgram(vs,ps);
    if (!ctx||!w||(!pcf&&!w->road)) return false;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext1> modern;
    if (pcf||w->b3Rows||w->materialRows) ctx->QueryInterface(IID_PPV_ARGS(&modern));
    const UINT rows=w->materialRows?w->materialRows:!pcf?0u:w->b0Rows<8?7u:8u;
    if (rows&&!weatherConstants(ctx,modern.Get(),0,rows)) return false;
    if (w->b3Rows&&!weatherConstants(ctx,modern.Get(),3,w->b3Rows)) return false;
    return weatherViews(ctx,w->materialTex|(pcf?1u:0u),w->materialSam|(pcf?32u:0u),w->optionalTex);
}
} // namespace ts4dxr::native
