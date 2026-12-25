#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <algorithm>
#include <cstring>
#include <memory>

namespace ts4dxr::detail {
using Microsoft::WRL::ComPtr;
using Resource = ComPtr<ID3D12Resource>;
using u64 = std::uint64_t;
using u32 = std::uint32_t;

inline void check(HRESULT hr, const char* text) {
    if (SUCCEEDED(hr)) return;
    char msg[256];
    std::snprintf(msg, sizeof(msg), "%s failed (0x%08x)", text, static_cast<unsigned>(hr));
    throw std::runtime_error(msg);
}
#define TS4DX_CALL(call) ::ts4dxr::detail::check((call), #call)

inline void transition(ID3D12GraphicsCommandList* l, ID3D12Resource* resource,
                       D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    l->ResourceBarrier(1, &b);
}

inline void uav(ID3D12GraphicsCommandList* l, ID3D12Resource* resource) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = resource;
    l->ResourceBarrier(1, &b);
}

struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    Handle(Handle const&) = delete;
    Handle& operator=(Handle const&) = delete;
    ~Handle() { if (value) CloseHandle(value); }
};

struct Device {
    ComPtr<ID3D12Device5> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> done;
    Handle event;
    DXGI_ADAPTER_DESC1 desc{};
    UINT64 serial = 0, frequency = 0;

    void open(IDXGIAdapter1* adapter, bool shared) {
        TS4DX_CALL(adapter->GetDesc1(&desc));
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            throw std::runtime_error("Software adapter cannot verify hardware ray tracing");
        TS4DX_CALL(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 caps{};
        TS4DX_CALL(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &caps, sizeof(caps)));
        if (caps.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
            throw std::runtime_error("DXR 1.1 inline RayQuery unsupported");
        D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_5};
        TS4DX_CALL(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)));
        if (sm.HighestShaderModel < D3D_SHADER_MODEL_6_5)
            throw std::runtime_error("Shader model 6.5 required");
        D3D12_COMMAND_QUEUE_DESC q{};
        q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        TS4DX_CALL(device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
        TS4DX_CALL(queue->GetTimestampFrequency(&frequency));
        TS4DX_CALL(device->CreateFence(0, shared ? D3D12_FENCE_FLAG_SHARED : D3D12_FENCE_FLAG_NONE,
                                      IID_PPV_ARGS(&done)));
        event.value = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event.value) throw std::runtime_error("CreateEvent failed");
    }

    Resource buffer(u64 size, D3D12_HEAP_TYPE heap = D3D12_HEAP_TYPE_DEFAULT,
                    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON,
                    D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) const {
        D3D12_HEAP_PROPERTIES props{};
        props.Type = heap;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        d.Width = size;
        d.Height = 1;
        d.DepthOrArraySize = 1;
        d.MipLevels = 1;
        d.SampleDesc.Count = 1;
        d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        d.Flags = flags;
        Resource r;
        TS4DX_CALL(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &d,
                                                  state, nullptr, IID_PPV_ARGS(&r)));
        return r;
    }

    Resource upload(const void* data, u64 size) const {
        Resource dst = buffer(size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        D3D12_RANGE empty{0,0};
        void* ptr = nullptr;
        TS4DX_CALL(dst->Map(0, &empty, &ptr));
        std::memcpy(ptr, data, size);
        dst->Unmap(0, nullptr);
        return dst;
    }

    Resource storage(u64 size, D3D12_RESOURCE_STATES state) const {
        return buffer(size, D3D12_HEAP_TYPE_DEFAULT, state, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    }

    UINT64 completed() const {
        const UINT64 value = done->GetCompletedValue();
        if (value == UINT64_MAX) {
            check(device->GetDeviceRemovedReason(), "D3D12 device removed");
            throw std::runtime_error("DXR fence unavailable");
        }
        return value;
    }
    void wait(UINT64 token, DWORD timeout=3000) const {
        if (completed() >= token) return;
        TS4DX_CALL(done->SetEventOnCompletion(token, event.value));
        if (WaitForSingleObject(event.value, timeout) != WAIT_OBJECT_0 || completed() < token)
            throw std::runtime_error("Timed out waiting for D3D12 queue");
    }
};

struct Commands {
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList4> list;
    UINT64 token = 0;

    void init(Device& d) {
        TS4DX_CALL(d.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)));
        TS4DX_CALL(d.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(),
                                              nullptr, IID_PPV_ARGS(&list)));
        TS4DX_CALL(list->Close());
    }
    void begin() {
        TS4DX_CALL(alloc->Reset());
        TS4DX_CALL(list->Reset(alloc.Get(), nullptr));
    }
    void close() { TS4DX_CALL(list->Close()); }
    void execute(Device& d) {
        ID3D12CommandList* lists[] = {list.Get()};
        d.queue->ExecuteCommandLists(1, lists);
        token = ++d.serial;
        TS4DX_CALL(d.queue->Signal(d.done.Get(), token));
    }
};

struct Pipeline {
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso;
    void init(Device& d, D3D12_ROOT_PARAMETER* p, UINT count, D3D12_SHADER_BYTECODE shader) {
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = count;
        desc.pParameters = p;
        ComPtr<ID3DBlob> blob, errors;
        HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors);
        if (FAILED(hr) && errors)
            throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
        check(hr, "Serialize root signature");
        TS4DX_CALL(d.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                IID_PPV_ARGS(&root)));
        D3D12_COMPUTE_PIPELINE_STATE_DESC state{};
        state.pRootSignature = root.Get();
        state.CS = shader;
        TS4DX_CALL(d.device->CreateComputePipelineState(&state, IID_PPV_ARGS(&pso)));
    }
    void bind(ID3D12GraphicsCommandList* list) const noexcept {
        list->SetPipelineState(pso.Get());
        list->SetComputeRootSignature(root.Get());
    }
};

struct Scene {
    Resource vertices, blas, tlas, scratch, instances;
    D3D12_RAYTRACING_GEOMETRY_DESC geom{};
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bottom{}, top{};
    // Set before create(). A pose that changes every frame prefers a cheap
    // build and permits updates from the BLAS of the previous frame.
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS quality=D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    Scene() = default;
    Scene(Scene const&) = delete; // bottom points into this struct
    Scene& operator=(Scene const&) = delete;

    void create(Device& d, const float* xyz, UINT vertexCount, UINT reserve=0) {
        if (!xyz || !vertexCount || vertexCount % 3 || vertexCount > 30000000)
            throw std::invalid_argument("Invalid nonindexed triangle list");
        reserve=std::max(reserve,vertexCount);
        vertices=d.buffer(UINT64(reserve)*3*sizeof(float), D3D12_HEAP_TYPE_UPLOAD,
                          D3D12_RESOURCE_STATE_GENERIC_READ);
        geom.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geom.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geom.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geom.Triangles.VertexCount = reserve;
        geom.Triangles.VertexBuffer = {vertices->GetGPUVirtualAddress(), 3*sizeof(float)};
        bottom.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        bottom.Inputs.Flags = quality;
        bottom.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        bottom.Inputs.NumDescs = 1;
        bottom.Inputs.pGeometryDescs = &geom;
        top.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        top.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        top.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        top.Inputs.NumDescs = 1;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO a{}, b{};
        d.device->GetRaytracingAccelerationStructurePrebuildInfo(&bottom.Inputs,&a);
        d.device->GetRaytracingAccelerationStructurePrebuildInfo(&top.Inputs,&b);
        if (!a.ResultDataMaxSizeInBytes || !b.ResultDataMaxSizeInBytes)
            throw std::runtime_error("Cannot prebuild acceleration structures");
        blas = d.storage(a.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
        tlas = d.storage(b.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
        scratch = d.storage(std::max({a.ScratchDataSizeInBytes, a.UpdateScratchDataSizeInBytes, b.ScratchDataSizeInBytes}),
                            D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        bottom.DestAccelerationStructureData = blas->GetGPUVirtualAddress();
        top.DestAccelerationStructureData = tlas->GetGPUVirtualAddress();
        bottom.ScratchAccelerationStructureData = top.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
        D3D12_RAYTRACING_INSTANCE_DESC instance{};
        instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1;
        instance.InstanceMask = 255;
        instance.AccelerationStructure = bottom.DestAccelerationStructureData;
        instances = d.upload(&instance, sizeof(instance));
        top.Inputs.InstanceDescs = instances->GetGPUVirtualAddress();
        if (!rewrite(d,xyz,vertexCount)) throw std::runtime_error("BLAS prebuild capacity mismatch");
    }

    // Only call once all commands referencing this scene have completed.
    // Rebuild acceleration data on every content change, retaining the allocations.
    bool rewrite(Device& d, const float* xyz, UINT n) {
        const UINT64 bytes=UINT64(n)*3*sizeof(float);
        if (!xyz || !n || n%3 || bytes>vertices->GetDesc().Width) return false;
        if (geom.Triangles.VertexCount!=n) {
            auto sizeInputs=bottom.Inputs;
            auto sizeGeom=geom;
            sizeGeom.Triangles.VertexCount=n;
            sizeInputs.pGeometryDescs=&sizeGeom;
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO a{};
            d.device->GetRaytracingAccelerationStructurePrebuildInfo(&sizeInputs,&a);
            if (!a.ResultDataMaxSizeInBytes || a.ResultDataMaxSizeInBytes>blas->GetDesc().Width ||
                std::max(a.ScratchDataSizeInBytes,a.UpdateScratchDataSizeInBytes)>scratch->GetDesc().Width) return false;
            geom.Triangles.VertexCount=n;
        }
        void* ptr=nullptr;
        D3D12_RANGE empty{0,0}, changed{0,static_cast<SIZE_T>(bytes)};
        TS4DX_CALL(vertices->Map(0,&empty,&ptr));
        std::memcpy(ptr,xyz,bytes);
        vertices->Unmap(0,&changed);
        return true;
    }
    // from is a finished BLAS with the same vertex count and flags, or 0.
    void build_bottom(ID3D12GraphicsCommandList4* l, D3D12_GPU_VIRTUAL_ADDRESS from=0) const noexcept {
        auto desc=bottom;
        if (from) {
            desc.Inputs.Flags|=D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
            desc.SourceAccelerationStructureData=from;
        }
        l->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
        // Both the BLAS and its scratch allocation must be visible to the TLAS build.
        uav(l, nullptr);
    }
    void build_top(ID3D12GraphicsCommandList4* l) const noexcept {
        l->BuildRaytracingAccelerationStructure(&top, 0, nullptr);
        uav(l, nullptr);
    }
};
} // namespace ts4dxr::detail
