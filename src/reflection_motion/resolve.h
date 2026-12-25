#pragma once
#include "../motion/motion.h"
#include "resolve_cs.h"

// One input-resolution motion field for ordinary DLAA/DLSS. No effect on
// reveal, depth or the actor/foliage vectors owned by ts4motion::Motion.
namespace ts4reflection {
using Microsoft::WRL::ComPtr;
namespace detail {
struct alignas(16) Params {
    float ray[3][4], old[3][4], projection[3][4];
    float raster[4], history[4], shift[4];
};
static_assert(sizeof(Params)==12*16);

// Invert just the camera-relative x,y,w rows. All perspective transforms
// used by the witness producer have their translational terms at zero.
inline bool inverse(const float* camera,float rows[3][4]) noexcept {
    const float* v[]={camera+20,camera+24,camera+32};
    if (std::abs(v[0][3])>1.e-5f || std::abs(v[1][3])>1.e-5f || std::abs(v[2][3])>1.e-5f) return false;
    double cofactor[3][3]{};
    for (unsigned i=0;i<3;i++) {
        const auto* a=v[(i+1)%3];
        const auto* b=v[(i+2)%3];
        for (unsigned j=0;j<3;j++)
            cofactor[i][j]=double(a[(j+1)%3])*b[(j+2)%3]-double(a[(j+2)%3])*b[(j+1)%3];
    }
    const double det=v[0][0]*cofactor[0][0]+v[0][1]*cofactor[0][1]+v[0][2]*cofactor[0][2];
    if (!(std::abs(det)>1.e-9)) return false;
    for (unsigned i=0;i<3;i++) for (unsigned j=0;j<3;j++)
        rows[i][j]=float(cofactor[j][i]/det);
    return true;
}

inline bool view(ID3D11ShaderResourceView* srv, ID3D11Device* device, DXGI_FORMAT fmt,
                 UINT width,UINT height,ComPtr<ID3D11Texture2D>& texture) noexcept {
    if (!srv) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC s{};
    srv->GetDesc(&s);
    if (s.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D || s.Texture2D.MostDetailedMip || s.Format!=fmt)
        return false;
    ComPtr<ID3D11Resource> res;
    srv->GetResource(&res);
    if (!res || FAILED(res.As(&texture))) return false;
    D3D11_TEXTURE2D_DESC t{};
    texture->GetDesc(&t);
    ComPtr<ID3D11Device> owner;
    texture->GetDevice(&owner);
    return owner.Get()==device && t.Width==width && t.Height==height && t.Format==fmt &&
           t.SampleDesc.Count==1 && t.MipLevels==1 && t.ArraySize==1 && (t.BindFlags&D3D11_BIND_SHADER_RESOURCE);
}
}

class Resolve {
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11ComputeShader> shader_;
    ComPtr<ID3D11Buffer> constants_;
    struct History {
        ComPtr<ID3D11ShaderResourceView> read;
        ComPtr<ID3D11UnorderedAccessView> write;
    };
    History history_[2];
    ComPtr<ID3D11Texture2D> output_;
    ComPtr<ID3D11UnorderedAccessView> result_;
    static constexpr auto format=DXGI_FORMAT_R16G16B16A16_FLOAT;
    UINT width_{},height_{},index_{};
    uint64_t frame_{},epoch_{},dispatches_{},seeds_{},steady_{},invalid_{},failed_{};
    std::array<float,36> previous_{};
    float jitterX_{},jitterY_{};
    bool ready_{},unavailable_{};

    bool prepare(ID3D11Device* dev,UINT width,UINT height) noexcept {
        if (dev!=device_.Get()) {
            clear();
            device_=dev;
        }
        if (width==width_ && height==height_) return !unavailable_;
        ready_=false;
        unavailable_=true;
        width_=width; height_=height;
        if (!shader_) {
            static_assert(garden_baked::sourceId(detail::source)==garden_baked::reflectionSource);
            if (FAILED(dev->CreateComputeShader(garden_baked::reflection,sizeof(garden_baked::reflection),
                                                 nullptr,&shader_))) return false;
        }
        if (!constants_) {
            D3D11_BUFFER_DESC b{}; b.ByteWidth=sizeof(detail::Params);
            b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(dev->CreateBuffer(&b,nullptr,&constants_))) return false;
        }
        result_.Reset(); output_.Reset();
        for (auto& h:history_) h={};
        D3D11_TEXTURE2D_DESC t{};
        t.Width=width; t.Height=height;
        t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
        t.Format=DXGI_FORMAT_R32_UINT;
        t.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        for (auto& h:history_) {
            ComPtr<ID3D11Texture2D> texture;
            if (FAILED(dev->CreateTexture2D(&t,nullptr,&texture)) ||
                FAILED(dev->CreateShaderResourceView(texture.Get(),nullptr,&h.read)) ||
                FAILED(dev->CreateUnorderedAccessView(texture.Get(),nullptr,&h.write))) return false;
        }
        t.Format=DXGI_FORMAT_R16G16_FLOAT;
        if (FAILED(dev->CreateTexture2D(&t,nullptr,&output_)) ||
            FAILED(dev->CreateUnorderedAccessView(output_.Get(),nullptr,&result_))) return false;
        unavailable_=false;
        return true;
    }

public:
    void clear() noexcept { *this=Resolve{}; }

    // Clean immediate context after ScreenBackend::render, before Evaluate.
    // The returned texture is borrowed. Never write into a source MV resource.
    ID3D11Texture2D* apply(ID3D11DeviceContext* ctx,uint64_t frame,const float* camera,
                          float jx,float jy,const ts4motion::Output& base,
                          ID3D11ShaderResourceView* witness,uint64_t epoch=0) noexcept {
        if (!witness) { ready_=false; return base.mv; }
        auto reject=[&]() { ready_=false; ++invalid_; return base.mv; };
        if (!ctx || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE || !base.valid || !base.mv ||
            !base.width || !base.height || !ts4_valid(camera) ||
            !(std::abs(jx)<=1.f && std::abs(jy)<=1.f)) return reject();
        // A ReShade context may return a wrapper. Check the owners of the
        // actual textures against each other, including our output.
        ComPtr<ID3D11Device> device,owner;
        ctx->GetDevice(&device);
        base.mv->GetDevice(&owner);
        ComPtr<ID3D11Texture2D> current,depth,mv;
        double a=0,b=0;
        detail::Params p{};
        if (!device || !owner || !detail::view(witness,owner.Get(),format,base.width,base.height,current) ||
            !detail::view(base.depthSRV,owner.Get(),DXGI_FORMAT_R32_FLOAT,base.width,base.height,depth) ||
            !detail::view(base.mvSRV,owner.Get(),DXGI_FORMAT_R16G16_FLOAT,base.width,base.height,mv) ||
            depth.Get()!=base.depth || mv.Get()!=base.mv || base.mv==output_.Get() ||
            base.reversed!=(camera[31]>0) ||
            !ts4motion::detail::projection(camera,a,b) || !detail::inverse(camera,p.ray)) return reject();
        if (!prepare(device.Get(),base.width,base.height)) { ++failed_; return base.mv; }

        ComPtr<ID3D11Device> outputOwner;
        output_->GetDevice(&outputOwner);
        if (outputOwner.Get()!=owner.Get()) return reject();
        const bool pair=ready_ && epoch==epoch_ && !base.reset && frame>frame_ && frame-frame_==1 &&
            !ts4motion::detail::cut(previous_.data(),camera) && detail::inverse(previous_.data(),p.old);
        // Translation alone separates the carrier and virtual projections.
        // On rotations, zooms and jitter-only changes keep the original bits.
        p.raster[0]=float(width_);p.raster[1]=float(height_);p.raster[2]=jx;p.raster[3]=jy;
        p.history[0]=jitterX_;p.history[1]=jitterY_;p.history[2]=float(a);p.history[3]=float(b);
        for (unsigned i=0;i<3;i++) {
            p.shift[i]=camera[i]-previous_[i];
            p.projection[0][i]=previous_[20+i];
            p.projection[1][i]=previous_[24+i];
            p.projection[2][i]=previous_[32+i];
        }
        const bool moving=pair && (p.shift[0]!=0 || p.shift[1]!=0 || p.shift[2]!=0);
        p.shift[3]=moving ? 1.f : pair ? -1.f : 0.f;
        ctx->UpdateSubresource(constants_.Get(),0,nullptr,&p,0,0);
        ID3D11ShaderResourceView* resources[]={witness,moving?history_[index_].read.Get():nullptr,base.depthSRV,base.mvSRV};
        ID3D11UnorderedAccessView* outputs[]={result_.Get(),history_[index_^1u].write.Get()};
        ctx->CSSetShader(shader_.Get(),nullptr,0);
        ctx->CSSetShaderResources(0,4,resources);
        ctx->CSSetConstantBuffers(0,1,constants_.GetAddressOf());
        ctx->CSSetUnorderedAccessViews(0,2,outputs,nullptr);
        ctx->Dispatch((width_+7)/8,(height_+7)/8,1);
        ID3D11UnorderedAccessView* nullOut[2]{};
        ID3D11ShaderResourceView* nullIn[4]{};
        ID3D11Buffer* nullCB=nullptr;
        ctx->CSSetUnorderedAccessViews(0,2,nullOut,nullptr);
        ctx->CSSetShaderResources(0,4,nullIn);
        ctx->CSSetConstantBuffers(0,1,&nullCB);
        ctx->CSSetShader(nullptr,nullptr,0);
        if (moving) ++dispatches_;
        else if (pair) ++steady_;
        else ++seeds_;

        index_^=1u;
        std::memcpy(previous_.data(),camera,sizeof(previous_));
        jitterX_=jx; jitterY_=jy;
        ready_=true; frame_=frame; epoch_=epoch;
        return moving ? output_.Get() : base.mv;
    }

    void report(FILE* fp) const noexcept {
        if (!fp) return;
        std::fprintf(fp,"reflectionMotion movingPasses=%llu seeded=%llu steady=%llu invalid=%llu failed=%llu last=%llu size=%ux%u\n",
            dispatches_,seeds_,steady_,invalid_,failed_,frame_,width_,height_);
    }
};
}
