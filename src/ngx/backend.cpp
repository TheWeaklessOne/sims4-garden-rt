#include "backend.h"
#include <wrl/client.h>
#include <cmath>
#include <cwchar>
#include <new>
#include <utility>
#include <nvsdk_ngx_helpers.h>
#include "../version.h"

namespace ts4ngx {
using Microsoft::WRL::ComPtr;
namespace {
constexpr char project[]="c3e42c9a-c2e4-4d62-a44e-20703ed147b2";

bool validMode(Mode m) {
    return m==Mode::DLAA || m==Mode::Quality || m==Mode::Balanced;
}
NVSDK_NGX_PerfQuality_Value quality(Mode m) {
    if (m==Mode::Quality) return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    if (m==Mode::Balanced) return NVSDK_NGX_PerfQuality_Value_Balanced;
    return NVSDK_NGX_PerfQuality_Value_DLAA;
}
const char* presetKey(Mode m) {
    if (m==Mode::Quality) return NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality;
    if (m==Mode::Balanced) return NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced;
    return NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA;
}
bool directory(const wchar_t* s) {
    if (!s || !s[0] || s[1]!=L':' || (s[2]!=L'\\' && s[2]!=L'/')) return false;
    const DWORD a=GetFileAttributesW(s);
    return a!=INVALID_FILE_ATTRIBUTES && (a&FILE_ATTRIBUTE_DIRECTORY);
}
bool validTex(ID3D11Texture2D* tex, ID3D11Device* device, const Config& cfg, DXGI_FORMAT& fmt) {
    if (!tex) return false;
    ComPtr<ID3D11Device> owner;
    tex->GetDevice(owner.GetAddressOf());
    if (owner.Get()!=device) return false;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    fmt=d.Format;
    return d.Width==cfg.inputW && d.Height==cfg.inputH && d.ArraySize==1 && d.MipLevels==1 &&
           d.SampleDesc.Count==1 && (d.BindFlags & D3D11_BIND_SHADER_RESOURCE)!=0;
}
} // namespace

struct Backend::State {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> output;
    ComPtr<ID3D11ShaderResourceView> view;
    ComPtr<ID3D11Query> done;
    NVSDK_NGX_FeatureCommonInfo common{};
    const wchar_t* directoryPath=nullptr;
    wchar_t search[2048]{}, logs[2048]{};
    NVSDK_NGX_Handle* handle=nullptr;
    NVSDK_NGX_Parameter *caps=nullptr, *parameters=nullptr;
    bool initialized=false, inFlight=false, needsReset=true;
    bool ending=false, waited=false; // teardown query issued, its wait already spent
    static constexpr unsigned maxFailures=8;
    unsigned failures=0; // NGX release calls refused since the last working create
    std::uint64_t evalCount=0, resetCount=0;
    Config config{};
};

Backend::~Backend() {
    // init() never starts over an occupied slot, so it is free here.
    if (reset() || unfinished) return;
    unfinished=p;
    p=nullptr;
}
bool Backend::pending() { return unfinished && unfinished->failures<State::maxFailures; }
Config Backend::current() const { return p?p->config:Config{}; }
std::uint64_t Backend::evaluations() const { return p?p->evalCount:0; }
ID3D11Texture2D* Backend::output() const { return p?p->output.Get():nullptr; }
ID3D11ShaderResourceView* Backend::srv() const { return p?p->view.Get():nullptr; }

bool Backend::fail(const char* operation, unsigned code) {
    if (p) p->needsReset=true;
    if (code) std::snprintf(last,sizeof(last),"%s (0x%08x)",operation,code);
    else std::snprintf(last,sizeof(last),"%s",operation);
    return false;
}

bool Backend::failRelease(const char* operation, unsigned code) {
    ++p->failures;
    return fail(operation,code);
}

bool Backend::init(ID3D11Device* dev, const wchar_t* dllDir, const wchar_t* writableDir) {
    if (!reset()) return false;
    if (unfinished) {
        Backend previous; // polls once without waiting, then releases or returns it
        std::swap(previous.p,unfinished);
    }
    if (unfinished) return fail(unfinished->inFlight ? "Previous DLSS session is still running on the GPU" :
        pending() ? "Previous DLSS session is not released yet" :
        "Previous DLSS session could not be released, DLSS is off until the game restarts");
    capability={};
    last[0]=0;
    if (!dev || dev->GetFeatureLevel()<D3D_FEATURE_LEVEL_11_0)
        return fail("D3D11 device/feature level unavailable");
    if (!directory(dllDir) || !directory(writableDir) ||
        std::wcslen(dllDir)>=2048 || std::wcslen(writableDir)>=2048)
        return fail("Specify existing local absolute directories for NGX and logs");
    wchar_t dll[2100]{};
    swprintf_s(dll,L"%s\\nvngx_dlss.dll",dllDir);
    DWORD attr=GetFileAttributesW(dll);
    if (attr==INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY))
        return fail("No nvngx_dlss.dll in supplied directory");
    UINT support=0;
    constexpr UINT required=D3D11_FORMAT_SUPPORT_SHADER_SAMPLE|D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW;
    if (FAILED(dev->CheckFormatSupport(DXGI_FORMAT_R16G16B16A16_FLOAT,&support)) || (support&required)!=required)
        return fail("Device lacks FP16 color SRV/UAV");
    p=new (std::nothrow) State;
    if (!p) return fail("Could not allocate backend");
    auto rollback=[&](const char* reason,unsigned status) {
        reset();
        return fail(reason,status);
    };
    p->device=dev;
    dev->GetImmediateContext(p->ctx.GetAddressOf());
    if (!p->ctx) return rollback("Immediate context missing",0);
    D3D11_QUERY_DESC queryDesc{D3D11_QUERY_EVENT,0};
    HRESULT hr=dev->CreateQuery(&queryDesc,p->done.GetAddressOf());
    if (FAILED(hr)) return rollback("CreateQuery(event)",hr);
    wcscpy_s(p->search,dllDir);
    wcscpy_s(p->logs,writableDir);
    p->directoryPath=p->search;
    p->common.PathListInfo={&p->directoryPath,1};
    p->common.LoggingInfo.MinimumLoggingLevel=NVSDK_NGX_LOGGING_LEVEL_ON;
    auto r=NVSDK_NGX_D3D11_Init_with_ProjectID(project,NVSDK_NGX_ENGINE_TYPE_CUSTOM,
                                             GARDEN_VERSION,p->logs,dev,&p->common);
    if (NVSDK_NGX_FAILED(r)) return rollback("Init_with_ProjectID",r);
    p->initialized=true;
    r=NVSDK_NGX_D3D11_GetCapabilityParameters(&p->caps);
    if (NVSDK_NGX_FAILED(r) || !p->caps) return rollback("GetCapabilityParameters",r);
    auto* a=p->caps;
    a->Get(NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver,&capability.needsDriver);
    a->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor,&capability.minDriverMajor);
    a->Get(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor,&capability.minDriverMinor);
    a->Get(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult,&capability.initResult);
    r=a->Get(NVSDK_NGX_Parameter_SuperSampling_Available,&capability.available);
    if (NVSDK_NGX_FAILED(r)) return rollback("SR capability query",r);
    if (capability.needsDriver) {
        char reason[128];
        std::snprintf(reason,sizeof(reason),"The NVIDIA driver is too old for this DLSS, version %u.%u or newer is needed",
            capability.minDriverMajor,capability.minDriverMinor);
        return rollback(reason,0);
    }
    if (!capability.available) return rollback("DLSS is not available on this graphics card",capability.initResult);
    return true;
}

bool Backend::optimal(Mode mode,UINT w,UINT h,Size& size) {
    size={};
    if (!p || !p->caps || !validMode(mode) || !w || !h ||
        w>D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || h>D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return fail("Invalid query or backend not initialized");
    float sharpness=0;
    auto r=NGX_DLSS_GET_OPTIMAL_SETTINGS(p->caps,w,h,quality(mode),&size.w,&size.h,&size.maxW,&size.maxH,&size.minW,&size.minH,&sharpness);
    if (NVSDK_NGX_FAILED(r)) return fail("DLSS optimal settings",r);
    if (!size.w || !size.h || size.w>w || size.h>h ||
        size.w<size.minW || size.w>size.maxW || size.h<size.minH || size.h>size.maxH ||
        (mode==Mode::DLAA && (size.w!=w || size.h!=h))) return fail("Invalid sizes from NGX");
    last[0]=0;
    return true;
}
bool Backend::retire() {
    if (!p) return true;
    if (p->inFlight) {
        if (!p->ending) {
            p->ctx->End(p->done.Get());
            p->ctx->Flush();
            p->ending=true;
            p->waited=false;
        }
        const ULONGLONG start=GetTickCount64();
        for (;;) {
            BOOL completed=FALSE;
            HRESULT hr=p->ctx->GetData(p->done.Get(),&completed,sizeof(completed),0);
            if ((hr==S_OK && completed) || FAILED(p->device->GetDeviceRemovedReason())) break;
            if (FAILED(hr)) return fail("DLSS teardown wait failed",hr);
            if (p->waited || GetTickCount64()-start>500) {
                p->waited=true;
                return fail("DLSS teardown wait timed out");
            }
            Sleep(1);
        }
        p->inFlight=p->ending=p->waited=false;
    }
    if (p->failures>=State::maxFailures) return fail("NGX release retries exhausted");
    if (p->handle) {
        auto r=NVSDK_NGX_D3D11_ReleaseFeature(p->handle);
        if (NVSDK_NGX_FAILED(r)) return failRelease("ReleaseFeature",r);
        p->handle=nullptr;
    }
    if (p->parameters) {
        auto r=NVSDK_NGX_D3D11_DestroyParameters(p->parameters);
        if (NVSDK_NGX_FAILED(r)) return failRelease("DestroyParameters",r);
        p->parameters=nullptr;
    }
    p->view.Reset();
    p->output.Reset();
    p->config={};
    p->needsReset=true;
    return true;
}

bool Backend::reset() {
    if (!p) return true;
    if (!retire()) return false;
    if (p->caps) {
        auto r=NVSDK_NGX_D3D11_DestroyParameters(p->caps);
        if (NVSDK_NGX_FAILED(r)) return failRelease("DestroyCapabilityParameters",r);
        p->caps=nullptr;
    }
    if (p->initialized) {
        auto r=NVSDK_NGX_D3D11_Shutdown1(p->device.Get());
        if (NVSDK_NGX_FAILED(r)) return failRelease("Shutdown1",r);
        p->initialized=false;
    }
    delete p;
    p=nullptr;
    return true;
}

bool Backend::create(const Config& cfg) {
    Size optimalInput;
    if (!optimal(cfg.mode,cfg.outW,cfg.outH,optimalInput)) return false;
    Config c=cfg;
    if (!c.inputW && !c.inputH) {c.inputW=optimalInput.w;c.inputH=optimalInput.h;}
    if (!c.inputW || !c.inputH || c.inputW<optimalInput.minW || c.inputW>optimalInput.maxW ||
        c.inputH<optimalInput.minH || c.inputH>optimalInput.maxH || c.inputW>c.outW || c.inputH>c.outH ||
        (c.mode==Mode::DLAA && (c.inputW!=c.outW || c.inputH!=c.outH)))
        return fail("Input dimensions outside NGX range");
    if (!retire()) return false;
    ComPtr<ID3D11Texture2D> color;
    ComPtr<ID3D11ShaderResourceView> view;
    D3D11_TEXTURE2D_DESC d{};
    d.Width=c.outW;d.Height=c.outH;d.SampleDesc.Count=d.MipLevels=d.ArraySize=1;
    d.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.Usage=D3D11_USAGE_DEFAULT;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
    HRESULT hr=p->device->CreateTexture2D(&d,nullptr,color.GetAddressOf());
    if (FAILED(hr)) return fail("Create DLSS output",hr);
    hr=p->device->CreateShaderResourceView(color.Get(),nullptr,view.GetAddressOf());
    if (FAILED(hr)) return fail("Create DLSS output SRV",hr);
    auto r=NVSDK_NGX_D3D11_AllocateParameters(&p->parameters);
    if (NVSDK_NGX_FAILED(r) || !p->parameters) return fail("AllocateParameters",r);
    auto flags=NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
        (c.reversedZ ? NVSDK_NGX_DLSS_Feature_Flags_DepthInverted : 0);
    p->parameters->Set(presetKey(c.mode),static_cast<unsigned>(NVSDK_NGX_DLSS_Hint_Render_Preset_K));
    NVSDK_NGX_DLSS_Create_Params params{};
    params.Feature={c.inputW,c.inputH,c.outW,c.outH,quality(c.mode)};
    params.InFeatureCreateFlags=flags;
    r=NGX_D3D11_CREATE_DLSS_EXT(p->ctx.Get(),&p->handle,p->parameters,&params);
    p->inFlight=true;p->ending=false;
    if (NVSDK_NGX_FAILED(r) || !p->handle) return fail("Create DLSS feature",r);
    p->output=color;
    p->view=view;
    p->config=c;
    p->failures=0;
    last[0]=0;
    return true;
}

bool Backend::evaluate(ID3D11DeviceContext* ctx,const Frame& f) {
    if (!p || !p->handle || !p->output || !ctx || ctx!=p->ctx.Get())
        return fail("Missing feature or wrong D3D11 immediate context");
    const auto& c=p->config;
    // ReShade can return a wrapped device from the context while child resources
    // expose the underlying one. Compare owners obtained through the same ABI.
    ComPtr<ID3D11Device> outputOwner;
    p->output->GetDevice(outputOwner.GetAddressOf());
    auto* dev=outputOwner.Get();
    if (!dev) return fail("Missing owner of NGX output");
    auto reject=[&](const char* role,ID3D11Texture2D* tex) {
        ComPtr<ID3D11Device> owner;
        D3D11_TEXTURE2D_DESC d{};
        if (tex) {tex->GetDesc(&d); tex->GetDevice(owner.GetAddressOf());}
        const char* cause=!tex?"null":tex==p->output.Get()?"output alias":
             owner.Get()!=dev?"different resource owner":d.Width!=c.inputW || d.Height!=c.inputH?"size":
             d.ArraySize!=1?"array":d.MipLevels!=1?"mip":d.SampleDesc.Count!=1?"MSAA":
             !(d.BindFlags&D3D11_BIND_SHADER_RESOURCE)?"no SRV":"format";
        std::snprintf(last,sizeof(last),"%s rejected (%s): %ux%u need %ux%u fmt=%u array=%u mip=%u samples=%u bind=0x%x owner=%p outputOwner=%p contextDevice=%p",
            role,cause,d.Width,d.Height,c.inputW,c.inputH,unsigned(d.Format),d.ArraySize,d.MipLevels,d.SampleDesc.Count,
            d.BindFlags,(void*)owner.Get(),(void*)dev,(void*)p->device.Get());
        p->needsReset=true;
        return false;
    };
    DXGI_FORMAT fmt{};
    if (!validTex(f.color,dev,c,fmt) || f.color==p->output.Get() ||
        (fmt!=DXGI_FORMAT_R8G8B8A8_UNORM && fmt!=DXGI_FORMAT_B8G8R8A8_UNORM &&
         fmt!=DXGI_FORMAT_R16G16B16A16_FLOAT && fmt!=DXGI_FORMAT_R11G11B10_FLOAT))
        return reject("color",f.color);
    if (!validTex(f.depth,dev,c,fmt) || fmt!=DXGI_FORMAT_R32_FLOAT)
        return reject("depth",f.depth);
    if (!validTex(f.motion,dev,c,fmt) || (fmt!=DXGI_FORMAT_R16G16_FLOAT && fmt!=DXGI_FORMAT_R32G32_FLOAT))
        return reject("motion",f.motion);
    if (!(std::abs(f.jitterX)<=0.50001f && std::abs(f.jitterY)<=0.50001f)) return fail("Invalid jitter");
    NVSDK_NGX_D3D11_DLSS_Eval_Params e{};
    e.Feature.pInColor=f.color;
    e.Feature.pInOutput=p->output.Get();
    e.pInDepth=f.depth;
    e.pInMotionVectors=f.motion;
    e.InRenderSubrectDimensions={c.inputW,c.inputH};
    // Both signs were checked on D3D11 with independent pan and per-axis jitter controls.
    e.InJitterOffsetX=f.jitterX;
    e.InJitterOffsetY=f.jitterY;
    e.InMVScaleX=e.InMVScaleY=1;
    e.InReset=f.reset||p->needsReset;
    auto r=NGX_D3D11_EVALUATE_DLSS_EXT(ctx,p->handle,p->parameters,&e);
    p->inFlight=true;p->ending=false;
    if (NVSDK_NGX_FAILED(r)) return fail("Evaluate DLSS",r);
    p->evalCount++;
    p->resetCount+=e.InReset?1:0;
    p->needsReset=false;
    last[0]=0;
    return true;
}

void Backend::report(std::FILE* f) const {
    if (!f) return;
    auto c=current();
    std::fprintf(f,"dlss init=%d available=%d (0x%x) created=%d mode=%d input=%ux%u output=%ux%u reversedZ=%d evaluations=%llu resets=%llu error=%s\n",
        int(p && p->initialized),capability.available,unsigned(capability.initResult),int(p && p->handle),int(c.mode),
        c.inputW,c.inputH,c.outW,c.outH,int(c.reversedZ),static_cast<unsigned long long>(evaluations()),
        static_cast<unsigned long long>(p?p->resetCount:0),last);
}

} // namespace ts4ngx
