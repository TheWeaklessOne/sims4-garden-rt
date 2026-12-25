#pragma once
#include <d3d11.h>
#include "probes_bytecode.h"

namespace ts4rad {
inline constexpr UINT width=256, height=256, samples=3, cbSlot=13;
inline constexpr DXGI_FORMAT format=DXGI_FORMAT_R16G16B16A16_FLOAT;

// b13 is bound only on GS. The first uint is an offset in pixels.
// Accept one non-instanced triangle list per draw. Output i within each
// triple has weights (2/3,1/6,1/6), rotated towards the i-th input vertex.
struct Placement { UINT basePixel=0, pad[3]{}; };
static_assert(sizeof(Placement)==16);

namespace detail {
struct Link {
    UINT vs,ps,ao;
    const unsigned char* data;
    SIZE_T size;
};
inline constexpr Link programs[]={
    {0x1ab8cd6c,0xe78e97fa,1,probe0,sizeof(probe0)},
    {0xcea485bc,0x1dc5c89e,2,probe1,sizeof(probe1)},
    {0x06324df5,0xa771ae3e,2,probe2,sizeof(probe2)},
    {0xf702609c,0xa03cea85,3,probe3,sizeof(probe3)},
    {0x322b3b68,0xda496cb5,2,probe4,sizeof(probe4)},
    {0xd947a7a0,0xe9fb9244,1,probe5,sizeof(probe5)},
    {0x51cafc9a,0xfecef4c1,1,probe6,sizeof(probe6)}
};
}
inline constexpr bool accepts(UINT vs,UINT ps) {
    for (const auto& p:detail::programs) if (p.vs==vs && p.ps==ps) return true;
    return false;
}
inline constexpr UINT aoSlot(UINT ps) {
    for (const auto& p:detail::programs) if (p.ps==ps) return p.ao;
    return ~UINT(0);
}
// All seven programs use this sampler exclusively for the screen SSAO.
// Prefer point + clamp for a 1x1 white map if the original uses a border.
inline constexpr UINT aoSampler(UINT ps) {
    for (const auto& p:detail::programs) if (p.ps==ps)
        return p.ps==0xe9fb9244 ? 1u : p.ao-1;
    return ~UINT(0);
}
inline HRESULT create(ID3D11Device* device,UINT vs,UINT ps,ID3D11GeometryShader** gs) {
    if (!gs) return E_POINTER;
    *gs=nullptr;
    if (!device) return E_INVALIDARG;
    for (const auto& p:detail::programs) if (p.vs==vs && p.ps==ps)
        return device->CreateGeometryShader(p.data,p.size,nullptr,gs);
    return E_INVALIDARG;
}
} // namespace ts4rad
