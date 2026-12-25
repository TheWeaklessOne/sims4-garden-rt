#pragma once
// Poses and wind of the last frame, kept on the GPU. Capture on the recording context,
// publish only actual submissions, rotate after the last scene list. The
// previous table remains stable during recording and execution. Map is never
// needed, even for the first pose. A metadata row is updated only when the
// number of candidates changes. It is the only CPU-to-GPU upload here.
#include "motion.h"
#include "wind.h"
#include <d3d11_1.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ts4motion::gpu {
inline constexpr UINT slot=124,poseRows=188,windRows=12,poseLimit=8,windLimit=32;
inline constexpr char selectHlsl[]=R"(
Buffer<float4> oldRows : register(t124);

bool validRoot(float4 a,float4 b,float4 c) {
    return all(abs(float3(a.w,b.w,c.w))<1.e6) &&
           all(abs(a.xyz)<100) && all(abs(b.xyz)<100) && all(abs(c.xyz)<100) &&
           abs(dot(cross(a.xyz,b.xyz),c.xyz))>1.e-6;
}
uint pickPose(float4 a,float4 b,float4 c) {
    uint count=(uint)oldRows[0].x;
    if(count==0 || count>8 || !validRoot(a,b,c))return 0;
    float3 root=float3(a.w,b.w,c.w);
    uint best=0;
    float d=1.e20,second=d;
    [loop] for(uint j=0;j<count;++j) {
        uint p=1+188*j;
        float4 x=oldRows[p],y=oldRows[p+1],z=oldRows[p+2];
        if(!validRoot(x,y,z))continue;
        float3 delta=float3(x.w,y.w,z.w)-root;
        float candidate=dot(delta,delta);
        if(candidate<d){second=d;d=candidate;best=p;}
        else second=min(second,candidate);
    }
    // Never choose by draw order or assign a tie between identical meshes.
    return (d<=.25 && second>2.25*d+.0004)?best:0;
}
uint pickWind(float4 scale,float4 material,float3 wave) {
    uint count=(uint)oldRows[0].x;
    if(count==0 || count>32 || !(scale.x>0 && scale.x<1000))return 0;
    uint best=0;
    [loop] for(uint j=0;j<count;++j) {
        uint p=1+12*j;
        if(!all(oldRows[p]==scale)||!all(oldRows[p+1]==material))continue;
        if(best!=0){
            if(oldRows[best+5].x!=oldRows[p+5].x)return 0;
#if defined(TYPE) && (TYPE == 7 || TYPE == 8 || TYPE == 10)
            if(oldRows[best+4].w!=oldRows[p+4].w||oldRows[best+5].w!=oldRows[p+5].w)return 0;
#endif
            if(any(oldRows[best+2].xyz!=oldRows[p+2].xyz) ||
               any(oldRows[best+3].xyz!=oldRows[p+3].xyz) ||
               any(oldRows[best+8]!=oldRows[p+8]) || any(oldRows[best+9]!=oldRows[p+9]) ||
               any(oldRows[best+10]!=oldRows[p+10]) || any(oldRows[best+11]!=oldRows[p+11]))
                return 0;
        }
        best=p;
    }
    if(!best || all(wave==oldRows[best+2].xyz))return 0;
    return best;
}
)";

struct Bindings {
    ComPtr<ID3D11Buffer> b0,b1,b2,b3;
    UINT first=0,decodeFirst=0,cameraFirst=0,seasonFirst=0;
    bool get(ID3D11DeviceContext* ctx,bool plant,bool season=false){
        ComPtr<ID3D11DeviceContext1> extended;
        ctx->QueryInterface(IID_PPV_ARGS(&extended));
        auto getSlot=[&](UINT s,ComPtr<ID3D11Buffer>& b,UINT& offset,UINT rows){
            UINT start=0,count=4096;
            if(extended)extended->VSGetConstantBuffers1(s,1,&b,&start,&count);
            else ctx->VSGetConstantBuffers(s,1,&b);
            if(!b||count<rows||start>4096)return false;
            D3D11_BUFFER_DESC d{};b->GetDesc(&d);
            offset=16*start;
            return (d.BindFlags&D3D11_BIND_CONSTANT_BUFFER) && offset<=d.ByteWidth && rows*16<=d.ByteWidth-offset;
        };
        return getSlot(0,b0,first,plant?3:poseRows) &&
               (!plant||getSlot(1,b1,decodeFirst,1)) &&
               (!plant||getSlot(2,b2,cameraFirst,9)) &&
               (!season||getSlot(3,b3,seasonFirst,4));
    }
};
struct Storage {ComPtr<ID3D11Buffer> contents;};
struct Bank {
    bool plant=false,ready=false,overflow=false;
    UINT span=0,limit=0,lastCount=0;
    uint64_t touched=0;
    ComPtr<ID3D11Buffer> table;
    ComPtr<ID3D11ShaderResourceView> view;
    std::vector<std::shared_ptr<Storage>> pool,submitted;
    bool create(ID3D11Device* dev,bool isPlant){
        plant=isPlant;
        limit=plant?windLimit:poseLimit;
        span=16*(plant?windRows:poseRows);
        D3D11_BUFFER_DESC d{};d.ByteWidth=16+span*limit;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        if(FAILED(dev->CreateBuffer(&d,nullptr,&table)))return false;
        D3D11_SHADER_RESOURCE_VIEW_DESC s{};
        s.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
        s.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;
        s.Buffer.NumElements=d.ByteWidth/16;
        return SUCCEEDED(dev->CreateShaderResourceView(table.Get(),&s,&view));
    }
    std::shared_ptr<Storage> idle()const {
        for(const auto& item:pool)if(item.use_count()==1)return item;
        return {};
    }
    bool full()const {return pool.size()>=4*limit;}
    std::shared_ptr<Storage> allocate(ID3D11Device* dev)const {
        auto item=std::make_shared<Storage>();
        D3D11_BUFFER_DESC d{};d.ByteWidth=span;
        if(FAILED(dev->CreateBuffer(&d,nullptr,&item->contents)))return {};
        return item;
    }
};
struct Issue {
    std::shared_ptr<Bank> bank;
    std::shared_ptr<Storage> shot;
};
struct Pipeline {
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
};

struct History {
    std::unordered_map<uint64_t,std::shared_ptr<Bank>> banks;
    Pipeline skin[2],foliage[detail::windLayouts];
    uint64_t frame=0,shots=0,poses=0,wind=0,replayed=0,bytes=0,failed=0,overflows=0,expired=0;
    uint64_t headers=0,activeFrames=0,lastActive=~uint64_t(0);
    static uint64_t group(uint64_t geom,UINT vs,UINT ps,UINT n,UINT first,INT base,uintptr_t dsv,
                          UINT instances=1,UINT firstInst=0){
        uint64_t q=14695981039346656037ull;
        const uint64_t fields[]={geom,vs,ps,n,first,UINT(base),dsv,instances,firstInst};
        for(auto v:fields)q=(q^v)*1099511628211ull;
        return q;
    }
    // mx guards the CPU tables only and is never held across a D3D call. The
    // issue keeps both the bank and the storage alive for the caller.
    bool capture(ID3D11Device* dev,ID3D11DeviceContext* ctx,Issue& issue,
                 const Bindings& cb,uint64_t key,bool plant,std::recursive_mutex* mx=nullptr){
        const auto guard=[mx]{return mx?std::unique_lock(*mx):std::unique_lock<std::recursive_mutex>();};
        const auto fail=[&]{auto lock=guard();++failed;return false;};
        if(!key)return fail();
        std::shared_ptr<Bank> fresh;
        {
            auto lock=guard();
            if(auto it=banks.find(key);it!=banks.end())issue.bank=it->second;
            else if(banks.size()>=384){++failed;return false;}
        }
        if(!issue.bank){
            fresh=std::make_shared<Bank>();
            if(!fresh->create(dev,plant))return fail();
            auto lock=guard();
            issue.bank=banks.try_emplace(key,fresh).first->second; // another recorder may have won
        }
        const auto& b=issue.bank;
        {
            auto lock=guard();
            if(b->plant!=plant){++failed;return false;}
            b->touched=frame;
            issue.shot=b->idle();
            if(!issue.shot&&b->full()){++failed;return false;}
        }
        if(!issue.shot){
            issue.shot=b->allocate(dev);
            if(!issue.shot)return fail();
            auto lock=guard();
            b->pool.push_back(issue.shot);
        }
        auto dst=issue.shot->contents.Get();
        D3D11_BOX src{cb.first,0,0,cb.first+(plant?48u:3008u),1,1};
        ctx->CopySubresourceRegion(dst,0,0,0,0,cb.b0.Get(),0,&src);
        if(plant){
            D3D11_BOX camera{cb.cameraFirst,0,0,cb.cameraFirst+144,1,1};
            ctx->CopySubresourceRegion(dst,0,48,0,0,cb.b2.Get(),0,&camera);
            // b1.x decodes positions; b1.w decodes the seasonal UV. Reuse
            // absolute-matrix row 5 rather than enlarging the history table.
            D3D11_BOX decode{cb.decodeFirst,0,0,cb.decodeFirst+16,1,1};
            ctx->CopySubresourceRegion(dst,0,80,0,0,cb.b1.Get(),0,&decode);
            if(cb.b3) {
                // Row 4 is part of the unused absolute matrix. The wind
                // path reads eye in row 3 and camera-relative rows 8..11.
                D3D11_BOX season{cb.seasonFirst+48,0,0,cb.seasonFirst+64,1,1};
                ctx->CopySubresourceRegion(dst,0,64,0,0,cb.b3.Get(),0,&season);
            }
        }
        return true;
    }
    void submit(const Issue& issue){
        auto& b=*issue.bank;
        if(frame!=lastActive){lastActive=frame;++activeFrames;}
        if(b.submitted.size()>=b.limit)b.overflow=true;
        else b.submitted.push_back(issue.shot);
        b.touched=frame;
        ++shots;bytes+=b.span;
        if(b.plant)++wind;else ++poses;
    }
    // GPU work of one Present. It owns its resources, so the caller can
    // issue it after releasing the lock which guards the tables.
    struct Table {
        std::shared_ptr<Bank> bank;
        std::vector<std::shared_ptr<Storage>> shots;
        bool header=false;
    };
    struct Rotation {
        std::vector<Table> tables;
        std::vector<std::shared_ptr<Bank>> expired;
    };
    static void publish(ID3D11DeviceContext* ctx,const Rotation& work){
        for(const auto& item:work.tables){
            const auto& b=*item.bank;
            const auto count=UINT(item.shots.size());
            for(UINT j=0;j<count;++j)
                ctx->CopySubresourceRegion(b.table.Get(),0,16+j*b.span,0,0,
                    item.shots[j]->contents.Get(),0,nullptr);
            if(item.header){
                const float header[4]={float(count),0,0,0};
                const D3D11_BOX top{0,0,0,16,1,1};
                ctx->UpdateSubresource(b.table.Get(),0,&top,header,0,0);
            }
        }
    }
    void rotate(bool discard,Rotation& work){
        ++frame;
        for(auto it=banks.begin();it!=banks.end();){
            auto& b=*it->second;
            const bool valid=!discard&&!b.overflow&&!b.submitted.empty();
            if(b.overflow)++overflows;
            if(valid||b.ready){
                UINT count=valid?UINT(b.submitted.size()):0;
                const bool header=count!=b.lastCount;
                if(header){b.lastCount=count;++headers;}
                if(count||header){
                    auto& item=work.tables.emplace_back();
                    item.bank=it->second;item.header=header;
                    if(valid)item.shots.swap(b.submitted);
                }
            }
            b.ready=valid;b.submitted.clear();b.overflow=false;
            if(frame-b.touched>90 && it->second.use_count()==1){
                work.expired.push_back(std::move(it->second));
                it=banks.erase(it);++expired;
            }else ++it;
        }
    }
    void report(std::string& out)const{
        if(!shots&&!failed)return;
        char line[480];
        std::snprintf(line,sizeof(line),"TS4MV gpu frames=%llu shots=%llu skin=%llu wind=%llu bytes=%llu active=%zu draws=%llu failed=%llu overflow=%llu expired=%llu headers=%llu activeFrames=%llu\n",
            frame,shots,poses,wind,bytes,banks.size(),replayed,failed,overflows,expired,headers,activeFrames);
        out+=line;
    }
};
} // ts4motion::gpu
