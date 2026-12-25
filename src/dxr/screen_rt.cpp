#include "screen_rt.h"
#include "core.h"
#include "../frame/camera.h"
#include <d3d11_4.h>
#include <array>
#include <vector>
#include <cmath>
#include <new>
#include <generated/updateFaces.h>
#include <generated/traceScreen.h>
#include <generated/reduceLobe.h>
#include <generated/resolveLobe.h>
#include <generated/composeScreen.h>
#include <generated/composeLive.h>
#include <generated/traceLamps.h>
#include <generated/filterLamps.h>

namespace ts4dxr {
using namespace detail;
namespace screen_detail {

struct Camera {
    float eye[3],a;
    float projX[3],b;
    float projY[3],bias;
    float projW[3],tol;
    float invX[3],radius;
    float invY[3],aoStrength;
    float invZ[3],reflectionDistance;
    u32 width,height,stepSize,faceCount;
    u32 frame,refresh,effects,debug;
    u32 samples,history,reflectMask,hasMaterial;
    float reflectionStrength,indirectDistance,indirectStrength,sunStrength;
    float jitterX,jitterY,sunDistance;
    u32 sunSamples;
    float toSun[3],sunAngle;
    float sunSoftening,sunBounce;
    float glow;
};
static_assert(sizeof(Camera)==55*sizeof(u32));

inline void msg(char* text,const char* why) noexcept { std::snprintf(text,384,"%s",why); }

bool setup(Camera& c, const ScreenFrame& f, const ScreenOptions& p,u32 w,u32 h) noexcept {
    if (!ts4_valid(f.camera) || !f.vertexCount || f.vertexCount%3 || f.vertexCount>3*262144 ||
            p.samples<1 || p.samples>16 || p.step<1 || p.step>2 || p.debug>13 || p.effects>7 ||
            p.history>3600 || !(p.aoRadius>=.04f && p.aoRadius<=16.f) ||
            !(p.aoStrength>=0 && p.aoStrength<=1.f) ||
            !(p.reflectionDistance>=.1f && p.reflectionDistance<=256.f) ||
            !(p.reflectionStrength>=0 && p.reflectionStrength<=1.f) ||
            !(p.indirectDistance>=.1f && p.indirectDistance<=32.f) ||
            !(p.indirectStrength>=0 && p.indirectStrength<=4.f) ||
            !(p.rayBias>=.0001f && p.rayBias<=.02f) || !(p.rayBias<p.aoRadius) ||
            !(p.relativeTolerance>=.0001f && p.relativeTolerance<=.02f) ||
            !(std::abs(p.jitterX)<=1.f && std::abs(p.jitterY)<=1.f)) return false;
    const auto* m=f.camera+20;
    // TS4 camera-relative XYW are homogeneous linear forms; the injected jitter
    // is applied in the vertex shader and therefore excluded from these rows.
    if (std::abs(m[3])>.00001f || std::abs(m[7])>.00001f || std::abs(m[15])>.00001f) return false;
    double mat[3][6]{},zw=0,ww=0;
    for (int i=0;i<3;i++) {
        c.eye[i]=f.camera[i];
        c.projX[i]=m[i];c.projY[i]=m[4+i];c.projW[i]=m[12+i];
        mat[0][i]=m[i];mat[1][i]=m[4+i];mat[2][i]=m[12+i];
        mat[i][i+3]=1;
        zw+=double(m[8+i])*m[12+i];ww+=double(m[12+i])*m[12+i];
    }
    for (int i=0;i<3;i++) {
        int pivot=i;
        for (int j=i+1;j<3;j++) if (std::abs(mat[j][i])>std::abs(mat[pivot][i])) pivot=j;
        if (std::abs(mat[pivot][i])<1e-10) return false;
        if (pivot!=i) std::swap(mat[pivot],mat[i]);
        const double k=mat[i][i];
        for (double& value:mat[i]) value/=k;
        for (int j=0;j<3;j++) if (j!=i) {
            const double b=mat[j][i];
            for (int col=0;col<6;col++) mat[j][col]-=b*mat[i][col];
        }
    }
    for(int i=0;i<3;i++) {
        c.invX[i]=float(mat[0][i+3]);c.invY[i]=float(mat[1][i+3]);c.invZ[i]=float(mat[2][i+3]);
    }
    c.a=float(zw/ww); c.b=m[11];
    c.bias=p.rayBias;c.tol=p.relativeTolerance;c.radius=p.aoRadius;c.aoStrength=p.aoStrength;
    c.reflectionDistance=p.reflectionDistance;
    c.width=w;c.height=h;c.stepSize=p.step;c.faceCount=f.vertexCount/3;
    c.frame=u32(f.frame);c.effects=p.effects;c.debug=p.debug;
    c.samples=p.samples;c.history=p.history;c.reflectMask=p.reflectMask;
    c.reflectionStrength=p.reflectionStrength;c.indirectDistance=p.indirectDistance;
    c.indirectStrength=p.indirectStrength;c.jitterX=p.jitterX;c.jitterY=p.jitterY;
    c.glow=p.glow>=0.f&&p.glow<=2.f?p.glow:0.f;
    c.sunSamples=1;c.sunDistance=1;c.toSun[1]=1;
    float solar=p.sun[0]*p.sun[0]+p.sun[1]*p.sun[1]+p.sun[2]*p.sun[2];
    if (p.sunStrength>0.f && p.sunStrength<=1.f && p.sun[1]>0 &&
        solar>1.e-5f && solar<1.e5f && p.sunSamples>=1 && p.sunSamples<=8 &&
        p.sunDistance>=.05f && p.sunDistance<=32.f &&
        p.sunAngle>=0.f && p.sunAngle<=.25f) {
        float inv=1.f/std::sqrt(solar);
        for (int i=0;i<3;i++) c.toSun[i]=p.sun[i]*inv;
        c.sunStrength=p.sunStrength;
        c.sunSoftening=p.sunSoftening>=0.f&&p.sunSoftening<=1.f?p.sunSoftening:0.f;
        c.sunBounce=p.sunBounce>=0.f&&p.sunBounce<=4.f?p.sunBounce:1.f;
        c.sunAngle=std::tan(p.sunAngle);
        c.sunSamples=p.sunSamples;
        c.sunDistance=p.sunDistance;
    }
    return true;
}

ComPtr<ID3D11Fence> openFence(Device& d,ID3D11Device5* to,ID3D12Fence* fence) {
    Handle h;
    TS4DX_CALL(d.device->CreateSharedHandle(fence,nullptr,GENERIC_ALL,nullptr,&h.value));
    ComPtr<ID3D11Fence> opened;
    TS4DX_CALL(to->OpenSharedFence(h.value,IID_PPV_ARGS(&opened)));
    return opened;
}

struct Image {
    Resource texture;
    ComPtr<ID3D11Texture2D> external;
    void create(Device& d,ID3D11Device5* d11,UINT w,UINT h,DXGI_FORMAT format,
                D3D12_CPU_DESCRIPTOR_HANDLE cpu,bool srv=false) {
        D3D12_RESOURCE_DESC tex{};
        tex.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex.Width=w;tex.Height=h;
        tex.DepthOrArraySize=tex.MipLevels=1;tex.SampleDesc.Count=1;
        tex.Format=format;
        tex.Flags=srv?D3D12_RESOURCE_FLAG_NONE:D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (d11) tex.Flags|=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET|D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type=D3D12_HEAP_TYPE_DEFAULT;
        auto initial=d11?D3D12_RESOURCE_STATE_COMMON:D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        TS4DX_CALL(d.device->CreateCommittedResource(&heap,d11?D3D12_HEAP_FLAG_SHARED:D3D12_HEAP_FLAG_NONE,
                                                  &tex,initial,nullptr,IID_PPV_ARGS(&texture)));
        if (d11) {
            Handle hnd;
            TS4DX_CALL(d.device->CreateSharedHandle(texture.Get(),nullptr,GENERIC_ALL,nullptr,&hnd.value));
            TS4DX_CALL(d11->OpenSharedResource1(hnd.value,IID_PPV_ARGS(&external)));
        }
        if (srv) d.device->CreateShaderResourceView(texture.Get(),nullptr,cpu);
        else d.device->CreateUnorderedAccessView(texture.Get(),nullptr,nullptr,cpu);
    }
};

// One upload per new topology. Reuse device-local buffers only when all
// submitted command slots holding this scene have completed.
struct Mesh : Scene {
    Resource tagUpload,gpuVertices,gpuTags;
    UINT capacity=0;
    u32 updates=0; // successive BLAS updates since the last full build
    // Corners of evenly spread triangles. They tell a moving crowd from a
    // different one, or another order of draws, with the same triangle count.
    std::array<float,3*1024> marks{};
    void mark(const float* xyz,u32 faces) noexcept {
        constexpr u32 count=u32(std::tuple_size_v<decltype(marks)>)/3;
        for (u32 i=0;i<count;++i) std::memcpy(&marks[3*i],xyz+9ull*(u64(i)*faces/count),3*sizeof(float));
    }
    bool follows(const Mesh& last) const noexcept {
        for (size_t i=0;i<marks.size();i+=3) {
            const float x=marks[i]-last.marks[i],y=marks[i+1]-last.marks[i+1],z=marks[i+2]-last.marks[i+2];
            if (!(x*x+y*y+z*z<.25f)) return false; // half a metre in one frame
        }
        return true;
    }
    void assign(Device& d,const ScreenFrame& f) {
        UINT n=f.vertexCount;
        UINT reserve=3;
        while (reserve<n) reserve*=2;
        if (n>capacity || !rewrite(d,f.xyz,n)) {
            create(d,f.xyz,n,reserve);
            capacity=reserve;
            tagUpload=d.buffer(4ull*(capacity/3),D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ);
            gpuVertices=d.buffer(12ull*capacity);
            gpuTags=d.buffer(4ull*(capacity/3));
            // Build from the device-local copy. The builder may walk the
            // vertices several times, each pass over PCIe from an upload heap.
            geom.Triangles.VertexBuffer.StartAddress=gpuVertices->GetGPUVirtualAddress();
            // Face attributes are owned by the serialized screen queue, independent of BLAS slots.
        }
        void* ptr=nullptr;
        D3D12_RANGE empty{0,0}, changed{0,SIZE_T(n/3)*4};
        TS4DX_CALL(tagUpload->Map(0,&empty,&ptr));
        std::memcpy(ptr,f.tags,changed.End);
        tagUpload->Unmap(0,&changed);
    }
};

// A dynamic suffix requires a separate BLAS. The second instance ID points
// to the base of its face range; the static color cache remains untouched.
struct Dual {
    Resource instances,tlas,scratch;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC input{};
    void assign(Device& d,const Mesh& stationary,const Mesh& moving,u32 offset) {
        if (!offset||offset>=262144) throw std::invalid_argument("Invalid static primitive count");
        if (!instances) {
            input.Inputs.Type=D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
            input.Inputs.NumDescs=2;
            input.Inputs.DescsLayout=D3D12_ELEMENTS_LAYOUT_ARRAY;
            input.Inputs.Flags=D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO a{};
            d.device->GetRaytracingAccelerationStructurePrebuildInfo(&input.Inputs,&a);
            if (!a.ResultDataMaxSizeInBytes || !a.ScratchDataSizeInBytes)
                throw std::runtime_error("Dual-geometry TLAS unavailable");
            instances=d.buffer(2*sizeof(D3D12_RAYTRACING_INSTANCE_DESC),D3D12_HEAP_TYPE_UPLOAD,
                               D3D12_RESOURCE_STATE_GENERIC_READ);
            tlas=d.storage(a.ResultDataMaxSizeInBytes,D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
            scratch=d.storage(a.ScratchDataSizeInBytes,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            input.Inputs.InstanceDescs=instances->GetGPUVirtualAddress();
            input.DestAccelerationStructureData=tlas->GetGPUVirtualAddress();
            input.ScratchAccelerationStructureData=scratch->GetGPUVirtualAddress();
        }
        D3D12_RAYTRACING_INSTANCE_DESC entries[2]{};
        for (auto& i:entries) {
            i.Transform[0][0]=i.Transform[1][1]=i.Transform[2][2]=1.f;
            i.InstanceMask=255;
        }
        entries[0].AccelerationStructure=stationary.blas->GetGPUVirtualAddress();
        entries[1].AccelerationStructure=moving.blas->GetGPUVirtualAddress();
        entries[1].InstanceID=offset;
        D3D12_RANGE empty{};
        void* ptr=nullptr;
        TS4DX_CALL(instances->Map(0,&empty,&ptr));
        std::memcpy(ptr,entries,sizeof(entries));
        instances->Unmap(0,nullptr);
    }
    void build(ID3D12GraphicsCommandList4* l) const noexcept {
        l->BuildRaytracingAccelerationStructure(&input,0,nullptr);
        uav(l,nullptr);
    }
};

struct FrameSlot {
    Commands cmd;
    Resource constants,retainProbe;
    std::shared_ptr<Mesh> mesh,pose;
    std::shared_ptr<Mesh> poseSource; // BLAS read by an update of this slot
    std::shared_ptr<Dual> dual;
};

template<class T,size_t N=4> struct Pool {
    std::array<std::shared_ptr<T>,N> pool{};
    std::shared_ptr<T> cached;
    // keep leaves the most recent entry alone, it is the source of an update.
    std::shared_ptr<T> acquire(bool keep=false) {
        std::shared_ptr<T>* empty=nullptr;
        for (auto& m:pool) {
            if (!m) empty=&m;
            else if (m.use_count()==(m==cached?2:1) && !(keep && m==cached)) return m;
        }
        if (!empty) throw std::runtime_error("No retired DXR geometry");
        return *empty=std::make_shared<T>();
    }
};

inline bool compatible(ID3D11Texture2D* tex, ID3D11Device* expected, DXGI_FORMAT fmt,u32 w,u32 h) {
    if (!tex) return false;
    D3D11_TEXTURE2D_DESC desc{};
    tex->GetDesc(&desc);
    ComPtr<ID3D11Device> owner;
    tex->GetDevice(&owner);
    return owner.Get()==expected && desc.Format==fmt && desc.SampleDesc.Count==1 &&
           desc.Width>=w && desc.Height>=h && desc.ArraySize==1 && desc.MipLevels==1;
}

} // namespace screen_detail
using namespace screen_detail;
} // namespace ts4dxr
// Every build that compiles the shaders of glow/glow_rt.hlsl has this light.
// The small test builds without them keep the ordinary passes.
#include "../glow/passes.h"
namespace ts4dxr {

struct ScreenBackend::State : Device {
    u32 width=0,height=0,n=0;
    u64 key=0,sync=0,lastFrame=0;
    bool broken=false,hasImage=false;
    std::uintptr_t initDevice=0;
    Image color,depth,result,effect,plane,specular,material,lighting,hydro,glass,motion;
    Image cells,lobe,lobeColor,lobePlane;
    Image room,lampRaw,lampSoft;
    GlowPasses glow;
    Image glowRaw,glowSoft;
    std::array<Resource,4> glowData;
    u32 gridStep=0;
    ComPtr<ID3D11ShaderResourceView> view,motionView;
    ComPtr<ID3D11ShaderResourceView> materialView,glassView,hydroView;
    std::vector<float> staticXYZ;
    std::vector<u32> staticTags;
    u64 generation=0;
    u32 activeInputs=0,retainedFaces=0,priorHistory=0,priorStep=0;
    ComPtr<ID3D12Fence> released;
    ComPtr<ID3D11Fence> released11,produced11;
    ComPtr<ID3D12DescriptorHeap> heap;
    Pipeline update;
    ComPtr<ID3D12PipelineState> rays,reduce,resolve,compose,composeLive,lampRays,lampFilter;
    std::array<FrameSlot,4> slots{};
    Resource attributes;
    Pool<Mesh> statics;
    Pool<Mesh,5> poses; // an update keeps the pose of the previous frame alive
    Pool<Dual> duals;
    u64 combinedKey=0;
    u32 combinedN=0;
    UINT increment=0;

    void init(ID3D11Device* input,u32 w,u32 h) {
        width=w;height=h;
        initDevice=reinterpret_cast<std::uintptr_t>(input);
        ComPtr<ID3D11Device5> d11;
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> base;
        ComPtr<IDXGIAdapter1> adapter;
        TS4DX_CALL(input->QueryInterface(IID_PPV_ARGS(&d11)));
        TS4DX_CALL(input->QueryInterface(IID_PPV_ARGS(&dxgi)));
        TS4DX_CALL(dxgi->GetAdapter(&base));
        TS4DX_CALL(base.As(&adapter));
        open(adapter.Get(),true);
        TS4DX_CALL(device->CreateFence(0,D3D12_FENCE_FLAG_SHARED,IID_PPV_ARGS(&released)));
        produced11=openFence(*this,d11.Get(),done.Get());
        released11=openFence(*this,d11.Get(),released.Get());
        const auto half4=DXGI_FORMAT_R16G16B16A16_FLOAT;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{};
        support.Format=half4;
        TS4DX_CALL(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,&support,sizeof(support)));
        if (!(support.Support2&D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD))
            throw std::runtime_error("FP16 typed UAV load unsupported");
        D3D12_DESCRIPTOR_HEAP_DESC descHeap{};
        descHeap.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        descHeap.NumDescriptors=20;
        descHeap.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        TS4DX_CALL(device->CreateDescriptorHeap(&descHeap,IID_PPV_ARGS(&heap)));
        increment=device->GetDescriptorHandleIncrementSize(descHeap.Type);
        color.create(*this,d11.Get(),w,h,half4,cpu(0),true);
        depth.create(*this,d11.Get(),w,h,DXGI_FORMAT_R32_FLOAT,cpu(1),true);
        result.create(*this,d11.Get(),w,h,half4,cpu(2));
        effect.create(*this,nullptr,w,h,half4,cpu(3));
        plane.create(*this,nullptr,w,h,half4,cpu(4));
        specular.create(*this,nullptr,w,h,half4,cpu(5));
        material.create(*this,d11.Get(),w,h,DXGI_FORMAT_R8G8B8A8_UNORM,cpu(6),true);
        lighting.create(*this,d11.Get(),w,h,DXGI_FORMAT_R8G8B8A8_UNORM,cpu(7),true);
        hydro.create(*this,d11.Get(),w,h,half4,cpu(8),true);
        glass.create(*this,d11.Get(),w,h,DXGI_FORMAT_R8G8B8A8_UNORM,cpu(9),true);
        motion.create(*this,d11.Get(),w,h,half4,cpu(10));
        room.create(*this,d11.Get(),w,h,DXGI_FORMAT_R11G11B10_FLOAT,cpu(15),true);
        TS4DX_CALL(d11->CreateShaderResourceView(result.external.Get(),nullptr,&view));
        TS4DX_CALL(d11->CreateShaderResourceView(motion.external.Get(),nullptr,&motionView));
        // These views are optional. A driver without support for reading an
        // imported guide can still run the original DXR and NGX paths.
        d11->CreateShaderResourceView(material.external.Get(),nullptr,&materialView);
        d11->CreateShaderResourceView(glass.external.Get(),nullptr,&glassView);
        d11->CreateShaderResourceView(hydro.external.Get(),nullptr,&hydroView);

        D3D12_DESCRIPTOR_RANGE ranges[]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,2,0,0},
                                         {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,3,0,0,2},
                                         {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,1,4,0,5},
                                         {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,4,5,0,6},
                                         {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,5,5,0,10},
                                         {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,10,0,15},
                                         {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,2,10,0,16}};
        D3D12_ROOT_PARAMETER params[9]{};
        params[0].ParameterType=params[1].ParameterType=params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[1].Descriptor.ShaderRegister=1;
        params[2].Descriptor.ShaderRegister=4;
        params[3].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[3].Descriptor.ShaderRegister=3;
        params[4].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[4].DescriptorTable={7,ranges};
        params[5].ParameterType=params[6].ParameterType=D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[6].Descriptor.ShaderRegister=1;
        params[7].ParameterType=D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[7].Descriptor.ShaderRegister=9;
        params[8].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[8].Constants={2,0,1};
        update.init(*this,params,9,{::updateFaces,sizeof(::updateFaces)});
        glow.init(*this,params,ranges,UINT(std::size(ranges)),18);
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature=update.root.Get();
        pipeline.CS={::traceScreen,sizeof(::traceScreen)};
        TS4DX_CALL(device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&rays)));
        pipeline.CS={::reduceLobe,sizeof(::reduceLobe)};
        TS4DX_CALL(device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&reduce)));
        pipeline.CS={::resolveLobe,sizeof(::resolveLobe)};
        TS4DX_CALL(device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&resolve)));
        pipeline.CS={::composeScreen,sizeof(::composeScreen)};
        TS4DX_CALL(device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&compose)));
        pipeline.CS={::composeLive,sizeof(::composeLive)};
        TS4DX_CALL(device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&composeLive)));
        pipeline.CS={::traceLamps,sizeof(::traceLamps)};
        TS4DX_CALL(device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&lampRays)));
        pipeline.CS={::filterLamps,sizeof(::filterLamps)};
        TS4DX_CALL(device->CreateComputePipelineState(&pipeline,IID_PPV_ARGS(&lampFilter)));
        // One GPU queue serializes readers and writers. The CPU never maps this memory.
        attributes=storage(80ull*262144,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        static_assert(sizeof(Camera)<=256 && sizeof(ts4lamps::Packet)==4096);
        for (auto& s:slots) {
            s.cmd.init(*this);
            s.constants=buffer(768+4096,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ);
            s.retainProbe=buffer(262144*4,D3D12_HEAP_TYPE_UPLOAD,D3D12_RESOURCE_STATE_GENERIC_READ);
        }
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu(UINT offset) const {
        auto handle=heap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr+=UINT64(increment)*offset;
        return handle;
    }

    // Maps that exist once per trace cell. A half-size grid needs a quarter
    // of the memory. The step only changes with the settings, so wait for
    // the queue before the descriptors are replaced.
    void grid(u32 step) {
        if (gridStep==step) return;
        if (serial) wait(serial);
        gridStep=0;
        const UINT w=(width+step-1)/step,h=(height+step-1)/step;
        const auto half4=DXGI_FORMAT_R16G16B16A16_FLOAT;
        // Level 1 on the left, the smaller ones stacked beside it (lobe.hlsli).
        const UINT aw=(w+1)/2+(w+3)/4,ah=(h+1)/2+8;
        cells=Image{};lobe=Image{};lobeColor=Image{};lobePlane=Image{};
        lampRaw=Image{};lampSoft=Image{};
        cells.create(*this,nullptr,w,h,half4,cpu(11));
        lobe.create(*this,nullptr,w,h,half4,cpu(12));
        lobeColor.create(*this,nullptr,aw,ah,half4,cpu(13));
        lobePlane.create(*this,nullptr,aw,ah,half4,cpu(14));
        lampRaw.create(*this,nullptr,w,h,half4,cpu(16));
        lampSoft.create(*this,nullptr,w,h,half4,cpu(17));
        glowRaw=Image{};glowSoft=Image{};
        glowRaw.create(*this,nullptr,w,h,half4,cpu(18));
        glowSoft.create(*this,nullptr,w,h,half4,cpu(19));
        gridStep=step;
    }

    // The bindings of the ray passes, after a change of the root signature.
    void bindScreen(ID3D12GraphicsCommandList* l,const FrameSlot& slot,u64 address) {
        auto& m=*slot.mesh;
        l->SetComputeRootShaderResourceView(0,(slot.dual?slot.dual->tlas:m.tlas)->GetGPUVirtualAddress());
        l->SetComputeRootShaderResourceView(1,m.gpuVertices->GetGPUVirtualAddress());
        l->SetComputeRootShaderResourceView(2,m.gpuTags->GetGPUVirtualAddress());
        l->SetComputeRootUnorderedAccessView(3,attributes->GetGPUVirtualAddress());
        l->SetComputeRootDescriptorTable(4,heap->GetGPUDescriptorHandleForHeapStart());
        l->SetComputeRootConstantBufferView(5,address+512);
        l->SetComputeRootConstantBufferView(6,address+768);
        l->SetComputeRootShaderResourceView(7,slot.retainProbe->GetGPUVirtualAddress());
    }

    void record(FrameSlot& slot,const Camera& cam,u32 staticFaces,bool changed,bool movingChanged,const ts4lamps::Packet* bulbs,bool shining) {
        // The three dispatches require independent b0 values. This slot's previous fence
        // has completed. Never patch a constant buffer that is still in flight.
        Camera stationary=cam,actor=cam;
        stationary.faceCount=staticFaces;
        actor.faceCount-=staticFaces;actor.refresh=1;actor.history=0;
        D3D12_RANGE empty{0,0};
        void* mapped=nullptr;
        TS4DX_CALL(slot.constants->Map(0,&empty,&mapped));
        auto* p=static_cast<unsigned char*>(mapped);
        std::memcpy(p,&stationary,sizeof(Camera));
        std::memcpy(p+256,&actor,sizeof(Camera));
        std::memcpy(p+512,&cam,sizeof(Camera));
        if (bulbs) std::memcpy(p+768,bulbs,4096);else std::memset(p+768,0,4096);
        slot.constants->Unmap(0,nullptr);
        auto address=slot.constants->GetGPUVirtualAddress();
        auto& m=*slot.mesh;
        slot.cmd.begin();
        auto l=slot.cmd.list.Get();
        constexpr auto common=D3D12_RESOURCE_STATE_COMMON, copy=D3D12_RESOURCE_STATE_COPY_DEST;
        constexpr auto read=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,write=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        auto upload=[&](Mesh& data,u32 faces,bool rebuild) {
            if (rebuild) {
                transition(l,data.gpuVertices.Get(),common,copy);
                transition(l,data.gpuTags.Get(),common,copy);
                l->CopyBufferRegion(data.gpuVertices.Get(),0,data.vertices.Get(),0,36ull*faces);
                l->CopyBufferRegion(data.gpuTags.Get(),0,data.tagUpload.Get(),0,4ull*faces);
                transition(l,data.gpuVertices.Get(),copy,read);
                transition(l,data.gpuTags.Get(),copy,read);
            } else {
                transition(l,data.gpuVertices.Get(),common,read);
                transition(l,data.gpuTags.Get(),common,read);
            }
        };
        const bool posed=slot.pose && movingChanged;
        upload(m,staticFaces,changed);
        if (slot.pose) upload(*slot.pose,cam.faceCount-staticFaces,movingChanged);
        if (changed) m.build_bottom(l);
        if (posed) slot.pose->build_bottom(l,slot.poseSource?slot.poseSource->blas->GetGPUVirtualAddress():0);
        if (changed) m.build_top(l);
        if (posed) slot.dual->build(l);
        transition(l,color.texture.Get(),common,read);
        transition(l,depth.texture.Get(),common,read);
        transition(l,material.texture.Get(),common,read);
        transition(l,lighting.texture.Get(),common,read);
        transition(l,hydro.texture.Get(),common,read);
        transition(l,glass.texture.Get(),common,read);
        transition(l,room.texture.Get(),common,read);
        transition(l,motion.texture.Get(),common,write);
        transition(l,result.texture.Get(),common,write);
        ID3D12DescriptorHeap* heaps[]={heap.Get()};
        l->SetDescriptorHeaps(1,heaps);
        update.bind(l);
        l->SetComputeRootShaderResourceView(0,(slot.dual?slot.dual->tlas:m.tlas)->GetGPUVirtualAddress());
        l->SetComputeRootDescriptorTable(4,heap->GetGPUDescriptorHandleForHeapStart());
        l->SetComputeRootConstantBufferView(6,address+768);
        l->SetComputeRootShaderResourceView(7,slot.retainProbe->GetGPUVirtualAddress());
        auto uploadFaces=[&](Mesh& data,u32 first,u32 count,bool moving) {
            l->SetComputeRootShaderResourceView(1,data.gpuVertices->GetGPUVirtualAddress());
            l->SetComputeRootShaderResourceView(2,data.gpuTags->GetGPUVirtualAddress());
            l->SetComputeRootUnorderedAccessView(3,attributes->GetGPUVirtualAddress()+80ull*first);
            l->SetComputeRootConstantBufferView(5,address+(moving?256:0));
            l->Dispatch((count+63)/64,1,1);
        };
        if (cam.refresh||cam.history||movingChanged) {
            uav(l,attributes.Get());
            if (cam.refresh||cam.history) uploadFaces(m,0,staticFaces,false);
            if (movingChanged) uploadFaces(*slot.pose,staticFaces,cam.faceCount-staticFaces,true);
            uav(l,attributes.Get());
        }
        l->SetComputeRootShaderResourceView(1,m.gpuVertices->GetGPUVirtualAddress());
        l->SetComputeRootShaderResourceView(2,m.gpuTags->GetGPUVirtualAddress());
        l->SetComputeRootUnorderedAccessView(3,attributes->GetGPUVirtualAddress());
        l->SetComputeRootConstantBufferView(5,address+512);
        uav(l,effect.texture.Get());
        uav(l,plane.texture.Get());
        uav(l,specular.texture.Get());
        l->SetPipelineState(rays.Get());
        const UINT group=8*cam.stepSize;
        l->Dispatch((width+group-1)/group,(height+group-1)/group,1);
        uav(l,effect.texture.Get());
        uav(l,plane.texture.Get());
        uav(l,specular.texture.Get());
        uav(l,cells.texture.Get());
        const UINT gw=(width+cam.stepSize-1)/cam.stepSize,gh=(height+cam.stepSize-1)/cam.stepSize;
        if ((cam.hasMaterial&32u) && (!cam.debug || cam.debug==7)) {
            // Only a lot with a burning lamp pays for these two passes.
            l->SetPipelineState(lampRays.Get());
            l->Dispatch((gw+7)/8,(gh+7)/8,1);
            uav(l,lampRaw.texture.Get());
            l->SetPipelineState(lampFilter.Get());
            l->Dispatch((gw+7)/8,(gh+7)/8,1);
            uav(l,lampSoft.texture.Get());
        }
        if (shining) {
            // Only a scene with a visible sign pays for these passes. The
            // other root signature needs all bindings again.
            auto& data=glowData[size_t(&slot-slots.data())];
            glow.upload(data,*this);
            l->SetComputeRootSignature(glow.root.Get());
            bindScreen(l,slot,address);
            glow.bind(l,data.Get());
            uav(l,glow.state.Get());
            l->SetPipelineState(glow.colour.Get());
            l->Dispatch(glow.packet.count,1,1);
            uav(l,glow.state.Get());
            l->SetPipelineState(glow.pick.Get());
            l->Dispatch(1,1,1);
            uav(l,glow.state.Get());
            l->SetPipelineState(glow.trace.Get());
            l->Dispatch((gw+7)/8,(gh+7)/8,1);
            uav(l,glowRaw.texture.Get());
            l->SetPipelineState(glow.filter.Get());
            l->Dispatch((gw+7)/8,(gh+7)/8,1);
            uav(l,glowSoft.texture.Get());
            l->SetComputeRootSignature(update.root.Get());
            bindScreen(l,slot,address);
        }
        if ((cam.effects&2u) || cam.debug) {
            l->SetPipelineState(reduce.Get());
            for (UINT level=1;level<=(cam.stepSize==1?7u:6u);++level) {
                const UINT round=(1u<<level)-1;
                l->SetComputeRoot32BitConstant(8,level,0);
                l->Dispatch((((gw+round)>>level)+7)/8,(((gh+round)>>level)+7)/8,1);
                uav(l,lobeColor.texture.Get());
                uav(l,lobePlane.texture.Get());
            }
        }
        l->SetPipelineState(resolve.Get());
        l->Dispatch((gw+7)/8,(gh+7)/8,1);
        uav(l,lobe.texture.Get());
        if (shining) {
            l->SetComputeRootSignature(glow.root.Get());
            bindScreen(l,slot,address);
            glow.bind(l,glowData[size_t(&slot-slots.data())].Get());
            l->SetPipelineState((!cam.debug && cam.stepSize==2 ? glow.composeLive : glow.compose).Get());
        } else
        l->SetPipelineState((!cam.debug && cam.stepSize==2 ? composeLive : compose).Get());
        l->Dispatch((width+7)/8,(height+7)/8,1);
        transition(l,m.gpuVertices.Get(),read,common);
        transition(l,m.gpuTags.Get(),read,common);
        if (slot.pose) {
            transition(l,slot.pose->gpuVertices.Get(),read,common);
            transition(l,slot.pose->gpuTags.Get(),read,common);
        }
        transition(l,color.texture.Get(),read,common);
        transition(l,depth.texture.Get(),read,common);
        transition(l,material.texture.Get(),read,common);
        transition(l,lighting.texture.Get(),read,common);
        transition(l,hydro.texture.Get(),read,common);
        transition(l,glass.texture.Get(),read,common);
        transition(l,room.texture.Get(),read,common);
        transition(l,motion.texture.Get(),write,common);
        transition(l,result.texture.Get(),write,common);
        slot.cmd.close();
    }

    bool render(const ScreenFrame& f,const ScreenOptions& p,char* error) {
        if (broken) return false;
        Camera c{};
        if (!f.ctx || !f.color || !f.depth || f.ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE ||
                !setup(c,f,p,width,height)) {
            msg(error,"Invalid camera, dimensions, ray parameters or input context"); return false;
        }
        ComPtr<ID3D11DeviceContext4> ctx;
        TS4DX_CALL(f.ctx->QueryInterface(IID_PPV_ARGS(&ctx)));
        ComPtr<ID3D11Device> owner,caller;
        // Compare texture owners to texture owners. ReShade may wrap the device
        // returned by a context, while child textures expose the native device.
        result.external->GetDevice(&owner);
        f.ctx->GetDevice(&caller);
        ComPtr<ID3D11Resource> z;
        f.depth->GetResource(&z);
        ComPtr<ID3D11Texture2D> depthTexture;
        if (!owner || !caller || (caller.Get()!=owner.Get() &&
                reinterpret_cast<std::uintptr_t>(caller.Get())!=initDevice)) {
            msg(error,"Context differs from both DXR init and output device");return false;
        }
        if (!z || FAILED(z.As(&depthTexture))) {msg(error,"Depth view is not a Texture2D");return false;}
        auto reject=[&](ID3D11Texture2D* tex,const char* label) {
            ComPtr<ID3D11Device> other;
            D3D11_TEXTURE2D_DESC d{};
            tex->GetDesc(&d); tex->GetDevice(&other);
            std::snprintf(error,384,"%s input %ux%u need %ux%u fmt=%u mip=%u array=%u samples=%u ownerMatchesOutput=%u ownerMatchesCtx=%u",
                label,d.Width,d.Height,width,height,unsigned(d.Format),d.MipLevels,d.ArraySize,d.SampleDesc.Count,
                unsigned(other.Get()==owner.Get()),unsigned(other.Get()==caller.Get()));
            return false;
        };
        if (!compatible(f.color,owner.Get(),DXGI_FORMAT_R16G16B16A16_FLOAT,width,height))
            return reject(f.color,"color");
        if (!compatible(depthTexture.Get(),owner.Get(),DXGI_FORMAT_R32_FLOAT,width,height))
            return reject(depthTexture.Get(),"depth");
        c.hasMaterial=compatible(f.material,owner.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,width,height)?(f.hasPCF?3u:1u):0u;
        if (compatible(f.lighting,owner.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,width,height)) c.hasMaterial|=4;
        if (compatible(f.hydro,owner.Get(),DXGI_FORMAT_R16G16B16A16_FLOAT,width,height)) c.hasMaterial|=8u|(f.hasMirror?128u:0u);
        if (compatible(f.glass,owner.Get(),DXGI_FORMAT_R8G8B8A8_UNORM,width,height)) c.hasMaterial|=16;
        if (f.lamps && f.lamps->count) c.hasMaterial|=32;
        if (f.reflectionMotion) c.hasMaterial|=64;
        if (((c.hasMaterial&32u) || p.emission>0.f || p.fire>0.f) && compatible(f.room,owner.Get(),DXGI_FORMAT_R11G11B10_FLOAT,width,height)) c.hasMaterial|=256;
        grid(p.step);
        auto completedValue=completed();
        FrameSlot* slot=nullptr;
        for (auto& s:slots) if (s.cmd.token<=completedValue) {
            s.mesh.reset();
            s.pose.reset();
            s.poseSource.reset();
            s.dual.reset();
            if (!slot) slot=&s;
        }
        if (!slot) {msg(error,"Screen DXR slots busy, keep original color");return false;}
        const bool prefix=f.staticTriangles && f.staticVersion;
        const u32 fixed=prefix ? f.staticTriangles : c.faceCount;
        const u64 staticKey=prefix ? f.staticVersion : f.geometryId;
        if (!fixed || fixed>c.faceCount) {msg(error,"Invalid static face range");return false;}
        // t4 only covers the static prefix during traversal. Keep the 54 dword
        // root constant layout. At most 262144 triangles, material IDs 1..9.
        c.reflectMask=(c.reflectMask & 4095u) | (fixed<<12);
        bool change=!statics.cached || n!=fixed || key!=staticKey || f.epoch!=generation;
        bool moving=fixed!=c.faceCount;
        bool movingChanged=moving && (change||!poses.cached||combinedN!=c.faceCount||combinedKey!=f.geometryId);
        // The mask of the caller already compared each triangle with the
        // cached version. Equal versions of one epoch are equal bytes.
        const bool compared=f.staticKeep && prefix && statics.cached && f.epoch==generation &&
            f.staticKeepFrom==key && f.staticKept<=fixed;
        // A synchronous fallback and the completed worker may publish the
        // same surfaces with different keys. Only reuse the static BLAS
        // for an identical ordered prefix in the same scene generation.
        // The dynamic suffix still has to pass its own refresh decision.
        if (change && compared) change=n!=fixed || f.staticKept!=fixed;
        else if (change && statics.cached && n==fixed && f.epoch==generation && f.tags && f.xyz &&
            staticTags.size()==fixed && staticXYZ.size()==9ull*fixed &&
            !std::memcmp(staticTags.data(),f.tags,sizeof(u32)*fixed) &&
            !std::memcmp(staticXYZ.data(),f.xyz,9ull*sizeof(float)*fixed))
            change=false;
        if (change||movingChanged) {
            if (!f.xyz || !f.tags) {msg(error,"Missing screen geometry");return false;}
            for (size_t i=change&&!(prefix&&f.staticChecked)?0:9ull*fixed;i<3ull*f.vertexCount;i++)
                if (!(std::abs(f.xyz[i])<1.e6f)) {msg(error,"Invalid vertex");return false;}
            if (movingChanged) for (u32 i=fixed;i<c.faceCount;++i)
                if (f.tags[i]!=6) {msg(error,"Dynamic suffix contains a static tag");return false;}
        }
        if (change) {
            auto fixedFrame=f;
            fixedFrame.vertexCount=fixed*3;
            slot->mesh=statics.acquire();
            slot->mesh->assign(*this,fixedFrame);
        } else slot->mesh=statics.cached;
        if (movingChanged) {
            auto poseFrame=f;
            poseFrame.vertexCount-=fixed*3;
            poseFrame.xyz+=fixed*9;
            poseFrame.tags+=fixed;
            slot->pose=poses.acquire(true);
            slot->pose->quality=D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD|
                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
            slot->pose->assign(*this,poseFrame);
            slot->pose->mark(poseFrame.xyz,poseFrame.vertexCount/3);
            // While the game deforms the same triangles, update the bounds of
            // the previous BLAS and rebuild its tree now and then. Hits are
            // exact either way, but the tree of another crowd is useless.
            const auto& last=poses.cached;
            slot->pose->updates=0;
            if (last && f.epoch==generation && !f.invalidate && last->updates<15 &&
                last->geom.Triangles.VertexCount==slot->pose->geom.Triangles.VertexCount &&
                slot->pose->follows(*last)) {
                slot->poseSource=last;
                slot->pose->updates=last->updates+1;
            }
            slot->dual=duals.acquire();
            slot->dual->assign(*this,*slot->mesh,*slot->pose,fixed);
        } else if (moving) {
            slot->pose=poses.cached;
            slot->dual=duals.cached;
        }
        const bool resetAll=!statics.cached || f.invalidate || f.epoch!=generation || f.frame<=lastFrame ||
            priorHistory!=p.history || priorStep!=p.step ||
            (p.history && f.frame-lastFrame>p.history);
        c.refresh=resetAll || change;
        retainedFaces=c.refresh?0:fixed;
        bool shining=false;
        // No loading screen is over within two seconds, a new scene after a jump of the camera is.
        const auto present=ts4glow::List::Clock::now();
        if (f.epoch!=generation || !statics.cached) glow.list.forget(present-glow.seen>std::chrono::seconds(2));
        glow.seen=present;
        glow.stale|=change || f.epoch!=generation || !statics.cached;
        const float neon=p.emission>0.f && p.emission<=2.f?p.emission:0.f,fire=p.fire>0.f && p.fire<=2.f?p.fire:0.f;
        if ((neon>0.f || (fire>0.f && f.lampList)) && (!p.debug || p.debug==7)) {
            using Clock=ts4glow::List::Clock;
            const auto began=Clock::now();
            shining=glow.list.pack(f.camera,f.lamps,f.frame,neon,p.emissionLit>=0.f&&p.emissionLit<=1.f?p.emissionLit:0.f,
                                   glow.packet,glow.points.data(),f.camera+20,f.lampList,f.lampListCount,fire,p.fireClock)>0;
            // Only the composition of these passes knows the flames of the game.
            shining|=glow.packet.flames>0;
            // The rest of a fifth of a millisecond goes to a newer list.
            if (f.xyz && f.tags) {
                glow.list.advance(f.xyz,f.tags,fixed,glow.stale,std::max(began+std::chrono::microseconds(200),Clock::now()+std::chrono::microseconds(50)));
                glow.stale=false;
            }
            if (f.glow) glow.count(*f.glow,std::chrono::duration<float,std::micro>(Clock::now()-began).count());
            glow.pipelines(*this);
        }
        if (change) {
            // Version also changes on unrelated edits. Retain the short-lived probes
            // only for exactly the same ordered triangle, kind and material payload.
            if (!resetAll && p.history && staticTags.size()==n && staticXYZ.size()==9ull*n) {
                D3D12_RANGE empty{},written{0,SIZE_T(fixed)*4};
                void* ptr=nullptr;
                TS4DX_CALL(slot->retainProbe->Map(0,&empty,&ptr));
                auto* mask=static_cast<u32*>(ptr);
                if (compared) {
                    std::memcpy(mask,f.staticKeep,written.End);
                    retainedFaces=f.staticKept;
                } else for (u32 i=0;i<fixed;++i) {
                    u32 keep=i<n && staticTags[i]==f.tags[i] &&
                        !std::memcmp(&staticXYZ[9*i],f.xyz+9*i,9*sizeof(float));
                    mask[i]=keep;
                    retainedFaces+=keep;
                }
                slot->retainProbe->Unmap(0,&written);
                if (retainedFaces) c.refresh=2;
            }
            staticXYZ.assign(f.xyz,f.xyz+9ull*fixed);
            staticTags.assign(f.tags,f.tags+fixed);
        }
        record(*slot,c,fixed,change,movingChanged,f.lamps,shining);

        D3D11_BOX area{0,0,0,width,height,1};
        ctx->CopySubresourceRegion(color.external.Get(),0,0,0,0,f.color,0,&area);
        ctx->CopySubresourceRegion(depth.external.Get(),0,0,0,0,depthTexture.Get(),0,&area);
        if (c.hasMaterial&1u) ctx->CopySubresourceRegion(material.external.Get(),0,0,0,0,f.material,0,&area);
        if (c.hasMaterial&4u) ctx->CopySubresourceRegion(lighting.external.Get(),0,0,0,0,f.lighting,0,&area);
        if (c.hasMaterial&8u) ctx->CopySubresourceRegion(hydro.external.Get(),0,0,0,0,f.hydro,0,&area);
        if (c.hasMaterial&16u) ctx->CopySubresourceRegion(glass.external.Get(),0,0,0,0,f.glass,0,&area);
        if (c.hasMaterial&256u) ctx->CopySubresourceRegion(room.external.Get(),0,0,0,0,f.room,0,&area);
        TS4DX_CALL(ctx->Signal(released11.Get(),++sync));
        ctx->Flush();
        TS4DX_CALL(queue->Wait(released.Get(),sync));
        slot->cmd.execute(*this);
        TS4DX_CALL(ctx->Wait(produced11.Get(),slot->cmd.token));
        statics.cached=slot->mesh;
        poses.cached=slot->pose;
        duals.cached=slot->dual;
        n=fixed;key=staticKey;
        activeInputs=c.hasMaterial;generation=f.epoch;
        priorHistory=p.history;priorStep=p.step;
        combinedN=c.faceCount;combinedKey=f.geometryId;lastFrame=f.frame;
        error[0]=0;
        return true;
    }
};

// GPU work which outlived its teardown wait. The state stays reachable, later
// teardowns and starts poll it without waiting. Render thread only.
template<class S> struct Unfinished {
    static inline std::vector<S*> states;
    static bool idle(S& s) noexcept {
        try {return !s.serial || s.completed()>=s.serial;}
        catch (...) {return FAILED(s.device->GetDeviceRemovedReason());}
    }
    static void collect() noexcept {
        std::erase_if(states,[](S* s) {if (!idle(*s)) return false;delete s;return true;});
    }
    static void keep(S* s) noexcept {try {states.push_back(s);} catch (...) {}}
};

ScreenBackend::~ScreenBackend() noexcept {reset();}
ID3D11ShaderResourceView* ScreenBackend::reflectionMotion() const noexcept {
    return (inputs()&64u)?state_->motionView.Get():nullptr;
}
ID3D11ShaderResourceView* ScreenBackend::materialGuide() const noexcept {
    auto active=inputs();
    if(!(active&1u)||((active&16u)&&!state_->glassView)||((active&8u)&&!state_->hydroView))return nullptr;
    return state_->materialView.Get();
}
ID3D11ShaderResourceView* ScreenBackend::glassGuide() const noexcept {
    return (inputs()&16u)?state_->glassView.Get():nullptr;
}
ID3D11ShaderResourceView* ScreenBackend::hydroGuide() const noexcept {
    return (inputs()&8u)?state_->hydroView.Get():nullptr;
}
std::uint32_t ScreenBackend::inputs() const noexcept {
    return state_ && state_->hasImage ? state_->activeInputs : 0;
}
std::uint32_t ScreenBackend::retained() const noexcept {
    return state_ && state_->hasImage ? state_->retainedFaces : 0;
}
bool ScreenBackend::broken() const noexcept {return !state_||state_->broken;}
void ScreenBackend::reset() noexcept {
    auto s=state_;
    state_=nullptr;
    Unfinished<State>::collect();
    if (!s) return;
    if (s->serial) {
        try {s->wait(s->serial,250);}
        catch (const std::exception& e) {msg(message_,e.what());}
    }
    if (Unfinished<State>::idle(*s)) delete s;
    else Unfinished<State>::keep(s);
}

bool ScreenBackend::init(ID3D11Device* d,u32 w,u32 h) noexcept {
    reset();
    if (!d || !w || !h || w>8192 || h>8192 || u64(w)*h>16600000) {
        msg(message_,"Invalid screen device or size");return false;
    }
    try {
        state_=new State;
        state_->init(d,w,h);
        message_[0]=0;
        return true;
    } catch (const std::exception& e) {msg(message_,e.what());}
    catch (...) {msg(message_,"Unknown screen DXR initialization error");}
    reset();
    return false;
}

ID3D11ShaderResourceView* ScreenBackend::render(const ScreenFrame& f,const ScreenOptions& options) noexcept {
    if (!state_) {msg(message_,"Screen DXR not initialized");return nullptr;}
    state_->hasImage=false;
    try {
        if (!state_->render(f,options,message_)) return nullptr;
        state_->hasImage=true;
        return state_->view.Get();
    } catch (const std::exception& e) {msg(message_,e.what());}
    catch (...) {msg(message_,"Unknown screen DXR execution error");}
    state_->broken=true;
    return nullptr;
}

ID3D11Texture2D* ScreenBackend::texture() const noexcept {
    return state_ && state_->hasImage ? state_->result.external.Get() : nullptr;
}
} // namespace ts4dxr
