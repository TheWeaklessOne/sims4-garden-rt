#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <vector>
#include "../frame/camera.h"
#include "../actors/outdoor.h"

// CPU-visible results from the draw that supplied the actual constant buffers.
// Frame is the execution frame, not the earlier recording frame.
namespace ts4probe {
struct Light {
    bool valid = false;
    uint64_t frame = 0;
    float toLight[3]{}, color[3]{}, eye[3]{};
    unsigned width = 0, height = 0, samples = 0;
    unsigned ps = 0;
    bool cameraValid = false, directionChecked = false, directColor = false;
    float rawLength = 0, shadowCosine = 0;
};
namespace impl {
using Microsoft::WRL::ComPtr;
using u64 = uint64_t;
using Context = ID3D11DeviceContext;
using Key = uintptr_t;
// Ground and roads in every weather. All 342 pixel programs of the outdoor
// table take saturate(dot(N,cb7[1].xyz)) and declare at least nine rows. In
// 3492 recorded dry ground draws rows 1 and 4 were those of the floor in the
// same frame. Rain and snow swap the programs, the buffer stays the same.
inline constexpr auto groundPixels=[]{
    std::array<unsigned,std::size(ts4outdoor::rows)> a{};
    for(size_t i=0;i<a.size();++i)a[i]=ts4outdoor::rows[i].ps;
    std::sort(a.begin(),a.end());
    return a;
}();
inline bool terrain(unsigned ps) {
    return ps && std::binary_search(groundPixels.begin(),groundPixels.end(),ps);
}
inline bool receiver(unsigned ps) {
    switch (ps) {
    case 0xe78e97fa: case 0x1dc5c89e: case 0xa771ae3e:
    case 0xb3bb2916: case 0x5b242887: case 0x1ec08261:
    case 0x7cedb523: case 0x954cb477: case 0x284540c5: return true;
    default: return terrain(ps);
    }
}
struct Tex {
    Key id = 0;
    unsigned w = 0, h = 0, samples = 0, fmt = 0, view = 0;
    template<class V, class D> void get(V* v, D& vd) {
        if (!v) return;
        ComPtr<ID3D11Resource> res;
        ComPtr<ID3D11Texture2D> t;
        v->GetResource(&res);
        if (!res || FAILED(res.As(&t))) return;
        D3D11_TEXTURE2D_DESC d{};
        t->GetDesc(&d);
        v->GetDesc(&vd);
        id = reinterpret_cast<Key>(t.Get());
        w = d.Width; h = d.Height; samples = d.SampleDesc.Count;
        fmt = d.Format; view = vd.Format;
    }
};
inline bool sameAspect(float w, float h, unsigned outW, unsigned outH) {
    return outW && outH && w > 0 && h > 0 &&
           std::abs(w*outH-h*outW) <= (std::max)(2.f*outW, .01f*h*outW);
}
struct Buffer {
    ComPtr<ID3D11Buffer> staging;
    unsigned size = 0, first = 0, count = 0;
    Key id = 0;
    std::vector<float> values;
    // A copy in the recording context captures the state at draw time, even
    // when the same dynamic CB is renamed or rebound before ExecuteCommandList.
    void take(Context* c, ID3D11DeviceContext1* c1, ID3D11Device* dev, bool ps, unsigned slot, unsigned regs) {
        ComPtr<ID3D11Buffer> src;
        UINT start=0, len=4096;
        if (c1) {
            if (ps) c1->PSGetConstantBuffers1(slot,1,&src,&start,&len);
            else c1->VSGetConstantBuffers1(slot,1,&src,&start,&len);
        } else {
            if (ps) c->PSGetConstantBuffers(slot,1,&src);
            else c->VSGetConstantBuffers(slot,1,&src);
        }
        if (!src) return;
        id=reinterpret_cast<Key>(src.Get());
        D3D11_BUFFER_DESC b{}; src->GetDesc(&b);
        size=b.ByteWidth;
        if (!size || size>65536 || size%16 || start>=size/16 || !len) return;
        first=start; count=(std::min)({len,size/16-start,regs});
        D3D11_BUFFER_DESC d{};
        d.ByteWidth=size;
        d.Usage=D3D11_USAGE_STAGING;
        d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateBuffer(&d,nullptr,&staging))) return;
        c->CopyResource(staging.Get(),src.Get());
    }
    bool read(Context* c) {
        if (!staging) return true;
        D3D11_MAPPED_SUBRESOURCE m{};
        HRESULT hr=c->Map(staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
        if (hr==DXGI_ERROR_WAS_STILL_DRAWING) return false;
        if (SUCCEEDED(hr)) {
            values.resize(count*4);
            std::memcpy(values.data(),static_cast<const unsigned char*>(m.pData)+first*16,count*16);
            c->Unmap(staging.Get(),0);
        }
        staging.Reset();
        return true;
    }
};
struct Event {
    unsigned ps=0;
    Tex color,depth;
    D3D11_VIEWPORT vp{};
    unsigned comparison=0;
    bool main=false;
    enum { PS7,VS2,VS4,N };
    Buffer cb[N];
    unsigned width() const { return vp.Width>0 && vp.Width<=32768 ? unsigned(vp.Width+.5f):color.w; }
    unsigned height() const { return vp.Height>0 && vp.Height<=32768 ? unsigned(vp.Height+.5f):color.h; }
    void targets(Context* c, unsigned w, unsigned h) {
        ComPtr<ID3D11RenderTargetView> rt;
        ComPtr<ID3D11DepthStencilView> z;
        c->OMGetRenderTargets(1,&rt,&z);
        D3D11_RENDER_TARGET_VIEW_DESC rtd{}; D3D11_DEPTH_STENCIL_VIEW_DESC zd{};
        color.get(rt.Get(),rtd); depth.get(z.Get(),zd);
        UINT n=1; c->RSGetViewports(&n,&vp);
        if (!n) vp={};
        main=color.id && depth.id && color.samples==depth.samples &&
             sameAspect(float(width()),float(height()),w,h) &&
             width()>=w/3 && height()>=h/3 &&
             (color.view==DXGI_FORMAT_B8G8R8A8_UNORM || color.view==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
              color.view==DXGI_FORMAT_R8G8B8A8_UNORM || color.view==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
              color.view==DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    void constants(Context* c, ID3D11Device* device) {
        ComPtr<ID3D11DeviceContext1> newer;
        c->QueryInterface(IID_PPV_ARGS(&newer));
        cb[PS7].take(c,newer.Get(),device,true,7,9);
        cb[VS2].take(c,newer.Get(),device,false,2,18);
        cb[VS4].take(c,newer.Get(),device,false,4,13);
        ComPtr<ID3D11SamplerState> cmp; c->PSGetSamplers(5,1,&cmp);
        if (cmp) {D3D11_SAMPLER_DESC d{};cmp->GetDesc(&d);
            if (D3D11_DECODE_IS_COMPARISON_FILTER(d.Filter)) comparison=d.ComparisonFunc;
        }
    }
    Light decoded(u64 frame) const {
        Light r{};
        r.frame=frame; r.width=width(); r.height=height(); r.samples=color.samples; r.ps=ps;
        auto& cam=cb[VS2].values;
        if (cam.size()>=72 && ts4_valid(cam.data())) {
            std::copy_n(cam.data(),3,r.eye);
            r.cameraValid=true;
        }
        const auto& b=cb[PS7].values;
        if (!receiver(ps) || b.size()<20) return r;
        // The TS4 shader evaluates saturate(dot(N,cb7[1].xyz)). The row
        // therefore points FROM the surface TO the source in world axes.
        float len2=0;
        for(int j=0;j<3;j++) {
            const float a=b[4+j], c=b[16+j];
            if (!std::isfinite(a) || std::abs(a)>4 || !std::isfinite(c) || std::abs(c)>10000.f) return r;
            len2+=a*a;
        }
        if (len2<.25f || len2>2.25f) return r;
        r.rawLength=std::sqrt(len2);
        for(int j=0;j<3;j++) {
            r.toLight[j]=b[4+j]/r.rawLength;
            r.color[j]=b[16+j];
        }
        // The exterior wall and terrain PS mix rows 0,2,3. We preserve
        // row 4 in the common API but flag the alternative response.
        r.directColor=ps!=0xa771ae3e && !terrain(ps);
        r.valid=main && r.cameraValid;
        const auto& matrix=cb[VS4].values;
        if (matrix.size()>=44) {
            auto cosine=[&](int row){
                float dot=0, n=0;
                for(int j=0;j<3;j++) {float v=matrix[row*4+j]; dot+=v*r.toLight[j]; n+=v*v;}
                return n>1e-18f && std::isfinite(n) && std::isfinite(dot) ? dot/std::sqrt(n):0.f;
            };
            r.shadowCosine=cosine(10);
            const bool positive=comparison==D3D11_COMPARISON_GREATER_EQUAL || comparison==D3D11_COMPARISON_GREATER;
            const bool negative=comparison==D3D11_COMPARISON_LESS_EQUAL || comparison==D3D11_COMPARISON_LESS;
            if ((positive||negative) && std::abs(r.shadowCosine)>.97f &&
                std::abs(cosine(8))<.1f && std::abs(cosine(9))<.1f) {
                r.directionChecked=positive==(r.shadowCosine>0);
                if (!r.directionChecked) r.valid=false;
            }
        }
        return r;
    }
};
struct List {
    std::vector<Event> events;
    bool sampled=false, sampledTerrain=false;
};
struct Frame {
    u64 stamp=0;
    std::vector<List> lists;
    ComPtr<ID3D11Query> ready;
    Light best() const {
        Light result{}; uint64_t score=0;
        for (const auto& a:lists) for (const auto& e:a.events) {
            if (!e.main || !receiver(e.ps)) continue;
            const auto one=e.decoded(stamp);
            // Invalidate a stale result on malformed main-pass data. Prefer
            // any valid receiver from this execution frame over a bad one.
            if (!one.valid) {
                if (!score && e.cb[Event::PS7].id) result=one;
                continue;
            }
            uint64_t size=uint64_t(one.width)*one.height*8+(one.directionChecked?4:0)+
                (one.ps==0xe78e97fa ? 3:one.directColor ? 2:1);
            if (size>score) {result=one;score=size;}
        }
        return result;
    }
    bool collect(Context* c) {
        BOOL done=false;
        if (ready && !FAILED(c->GetData(ready.Get(),&done,sizeof(done),D3D11_ASYNC_GETDATA_DONOTFLUSH)) && !done) return false;
        for(auto& a:lists) for(auto& e:a.events) for(auto& buffer:e.cb) {
            if(!buffer.read(c)) return false;
        }
        return true;
    }
};
}
}
