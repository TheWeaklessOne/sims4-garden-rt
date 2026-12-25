#pragma once
// Direct3D side of glow.hlsli. Included by dxr/screen_rt.cpp only. The passes
// have a root signature of their own: the former one with five more bindings.
// Nothing here is created or bound before the setting is above zero.
#include "lights.h"
#include <generated/colourGlow.h>
#include <generated/pickGlow.h>
#include <generated/traceGlow.h>
#include <generated/filterGlow.h>
#include <generated/composeGlow.h>
#include <generated/composeGlowLive.h>

namespace ts4dxr::screen_detail {
struct GlowPasses {
    static constexpr UINT parameters=12,textures=2;
    static constexpr u64 pointsAt=7936,uploadBytes=pointsAt+sizeof(ts4glow::Point)*ts4glow::Lights*ts4glow::Points;
    static_assert(sizeof(ts4glow::Packet)<=pointsAt);
    ts4glow::List list;
    ts4glow::Packet packet{};
    std::array<ts4glow::Point,ts4glow::Lights*ts4glow::Points> points{};
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> colour,pick,trace,filter,compose,composeLive;
    Resource state;
    ts4glow::List::Clock::time_point seen{}; // last frame
    bool stale=true;

    // params are the nine of the ordinary passes, ranges their texture table.
    void init(Device& d,const D3D12_ROOT_PARAMETER* params,const D3D12_DESCRIPTOR_RANGE* ranges,UINT rangeCount,UINT firstTexture) {
        std::vector<D3D12_DESCRIPTOR_RANGE> table(ranges,ranges+rangeCount);
        table.push_back({D3D12_DESCRIPTOR_RANGE_TYPE_UAV,textures,13,0,firstTexture});
        D3D12_ROOT_PARAMETER all[parameters]{};
        std::copy_n(params,9,all);
        all[4].DescriptorTable={UINT(table.size()),table.data()};
        all[9].ParameterType=D3D12_ROOT_PARAMETER_TYPE_CBV;all[9].Descriptor.ShaderRegister=3;
        all[10].ParameterType=D3D12_ROOT_PARAMETER_TYPE_SRV;all[10].Descriptor.ShaderRegister=11;
        all[11].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;all[11].Descriptor.ShaderRegister=12;
        D3D12_ROOT_SIGNATURE_DESC desc{};desc.NumParameters=parameters;desc.pParameters=all;
        ComPtr<ID3DBlob> blob,errors;
        const HRESULT hr=D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&errors);
        if (FAILED(hr)&&errors) throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
        check(hr,"Serialize glow root signature");
        TS4DX_CALL(d.device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root)));
    }
    void pipelines(Device& d) {
        if (composeLive) return;
        auto make=[&](const void* code,size_t size,ComPtr<ID3D12PipelineState>& out) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC p{};p.pRootSignature=root.Get();p.CS={code,size};
            TS4DX_CALL(d.device->CreateComputePipelineState(&p,IID_PPV_ARGS(&out)));
        };
        make(::colourGlow,sizeof(::colourGlow),colour);
        make(::pickGlow,sizeof(::pickGlow),pick);
        make(::traceGlow,sizeof(::traceGlow),trace);
        make(::filterGlow,sizeof(::filterGlow),filter);
        make(::composeGlow,sizeof(::composeGlow),compose);
        state=d.storage(32ull*(2*ts4glow::Slots+1+ts4glow::Used),D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        make(::composeGlowLive,sizeof(::composeGlowLive),composeLive);
    }
    void count(GlowCounts& out,float us) const noexcept {
        const auto c=list.counts();
        out.faces=c.faces;out.lights=c.shapes;out.used=packet.count;out.pending=c.pending;
        out.buildUs=c.buildUs;out.buildFrames=c.buildFrames;out.builds=c.builds;out.restarts=c.restarts;
        out.frameUs=u32(us);out.maxFrameUs=std::max(out.maxFrameUs,out.frameUs);out.longFrames+=us>300.f;++out.frames;
    }
    void upload(Resource& target,Device& d) const {
        if (!target) target=d.buffer(uploadBytes,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ);
        D3D12_RANGE empty{0,0};void* ptr=nullptr;
        TS4DX_CALL(target->Map(0,&empty,&ptr));
        std::memcpy(ptr,&packet,sizeof(packet));
        std::memcpy(static_cast<unsigned char*>(ptr)+pointsAt,points.data(),sizeof(ts4glow::Point)*ts4glow::Points*packet.count);
        target->Unmap(0,nullptr);
    }
    void bind(ID3D12GraphicsCommandList* l,ID3D12Resource* data) const noexcept {
        l->SetComputeRootConstantBufferView(9,data->GetGPUVirtualAddress());
        l->SetComputeRootShaderResourceView(10,data->GetGPUVirtualAddress()+pointsAt);
        l->SetComputeRootUnorderedAccessView(11,state->GetGPUVirtualAddress());
    }
};
} // namespace ts4dxr::screen_detail
