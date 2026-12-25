#pragma once
#include "program.h"

namespace ts4motion {
class Replay {
    using Slot=const void*;
    using Batch=detail::Batch;
    // One set of private targets. A view never changes after publication.
    // The views and flags are read and published under mx, the pinned owner
    // keeps them alive for a recorder racing a change of the scene format.
    struct Frame {
        UINT width=0,height=0,samples=0,quality=0;
        bool reverse=false,wallReady=false,skinReady=false;
        ComPtr<ID3D11DepthStencilView> walls;
        ComPtr<ID3D11RenderTargetView> poseTarget;
        ComPtr<ID3D11ShaderResourceView> poseView;
        bool fits(const detail::Saved& s)const {
            return s.d.Width==width && s.d.Height==height && s.d.SampleDesc.Count==samples &&
                s.d.SampleDesc.Quality==quality && s.reverse==reverse;
        }
    };
    struct Data {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DepthStencilState> write[2],read[2],equal;
        gpu::History gpuHistory;
        ComPtr<ID3D11Buffer> zero;
        std::shared_ptr<Frame> frame;
        Batch executed;
        uint64_t generation=1;
        uint64_t wallDraws=0,poseDraws=0;
        uint64_t wallFrames=0,poseFrames=0,rawFrames=0;
    } d;
    // Only the immediate thread reads the results back. No lock.
    struct Reader {
        TS4Depth rawDepth, wallDepth;
        detail::Crop rawCrop, wallCrop, skinCrop;
    } reader;
    // mx covers CPU bookkeeping only. Recording workers and Present share it,
    // so a D3D call or a final COM Release under it can stop the whole game.
    // Pin owners inside, call D3D outside, release through Trash.
    mutable std::recursive_mutex mx;
    class Trash {
        std::vector<std::shared_ptr<void>> items;
    public:
        template<class T> void take(T& value){
            items.push_back(std::make_shared<T>(std::move(value)));
            value=T{};
        }
    };
    // FinishCommandList and destroy_command_list may be called with a
    // driver lock held. They must never wait for the renderer (mx), run
    // D3D, or release a reference to a COM resource. Pin the batch across a
    // draw/execute and recycle retired batches from the renderer only.
    using Record=std::shared_ptr<Batch>;
    std::mutex recordsMx;
    std::unordered_map<Slot,Record> records;
    std::vector<Record> retired;
    void unlink(Slot c) { // recordsMx held
        auto it=records.find(c);
        if(it==records.end())return;
        retired.emplace_back(std::move(it->second));
        records.erase(it);
    }
    Record findRecord(Slot c,bool create,Trash* trash=nullptr) { // mx held
        Trash local;
        if(!trash)trash=&local;
        Record result;
        std::vector<Record> toRecycle;
        {
            std::lock_guard lock(recordsMx);
            if(c) {
                if(auto it=records.find(c);it!=records.end())result=it->second;
                else if(create){
                    result=std::make_shared<Batch>();
                    result->generation=d.generation;
                    records.emplace(c,result);
                }
            }
            toRecycle.swap(retired);
        }
        for(auto& q:toRecycle){
            if(q.use_count()==1)recycle(*q,*trash);
            else trash->take(q); // its recorder may drop the other reference now
        }
        return result;
    }
    void clearRecords(Trash& trash){ // mx held
        std::lock_guard lock(recordsMx);
        trash.take(records);
        trash.take(retired);
    }
    void recycle(Batch& b,Trash& trash) { // mx held
        if(!b.shots.empty())trash.take(b.shots);
    }
    void resetImages(Trash& trash){ // mx held
        trash.take(d.frame);
        trash.take(d.executed);trash.take(d.gpuHistory.banks);
        clearRecords(trash);
        ++d.generation;
    }
    void renew(Trash& trash,ID3D11Device* dev=nullptr){ // mx held
        clearRecords(trash);
        const auto next=d.generation+1;
        trash.take(d);
        d.generation=next;d.device=dev;
    }
    static ComPtr<ID3D11Device> deviceOf(ID3D11DeviceContext* ctx){
        ComPtr<ID3D11Device> dev;ctx->GetDevice(&dev);
        if(dev && dev->GetFeatureLevel()<D3D_FEATURE_LEVEL_11_0)dev.Reset();
        return dev;
    }
    bool attach(ID3D11Device* dev){ // mx held
        if(dev && !d.device)d.device=dev;
        return dev && d.device.Get()==dev;
    }
    // Create an immutable object without the lock and publish it once. Two
    // recorders may both build it, the later one adopts the published copy.
    template<class T,class Make>
    ComPtr<T> once(ComPtr<T>& slot,ID3D11Device* dev,Make make){
        ComPtr<T> value;
        {
            std::lock_guard lock(mx);
            if(d.device.Get()!=dev)return {};
            value=slot;
        }
        if(value)return value;
        if(FAILED(make(value.GetAddressOf())))return {};
        std::lock_guard lock(mx);
        if(d.device.Get()!=dev)return {};
        if(slot)return slot;
        slot=value;
        return value;
    }
    ComPtr<ID3D11DepthStencilState> depthState(ID3D11Device* dev,bool pose,bool exact,bool reverse){
        return once(exact?d.equal:pose?d.read[reverse]:d.write[reverse],dev,[&](ID3D11DepthStencilState** out){
            D3D11_DEPTH_STENCIL_DESC a{};
            a.DepthEnable=TRUE;
            a.DepthWriteMask=pose?D3D11_DEPTH_WRITE_MASK_ZERO:D3D11_DEPTH_WRITE_MASK_ALL;
            a.DepthFunc=exact?D3D11_COMPARISON_EQUAL:
                reverse?D3D11_COMPARISON_GREATER_EQUAL:D3D11_COMPARISON_LESS_EQUAL;
            a.StencilReadMask=D3D11_DEFAULT_STENCIL_READ_MASK;
            a.StencilWriteMask=D3D11_DEFAULT_STENCIL_WRITE_MASK;
            a.FrontFace=a.BackFace={D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_COMPARISON_ALWAYS};
            return dev->CreateDepthStencilState(&a,out);
        });
    }
    ComPtr<ID3D11Buffer> zeroBuffer(ID3D11Device* dev) {
        return once(d.zero,dev,[&](ID3D11Buffer** out){
            const float v[4]{};
            D3D11_BUFFER_DESC b{};b.ByteWidth=16;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            b.Usage=D3D11_USAGE_IMMUTABLE;
            D3D11_SUBRESOURCE_DATA sub{v,0,0};
            return dev->CreateBuffer(&b,&sub,out);
        });
    }
    gpu::Pipeline pipeline(ID3D11Device* dev,bool plant,int type){
        auto& shaders=plant?d.gpuHistory.foliage[type]:d.gpuHistory.skin[type];
        gpu::Pipeline out;
        out.vs=once(shaders.vs,dev,[&](ID3D11VertexShader** p){
            const auto code=detail::program(plant,type,false);
            return code.data?dev->CreateVertexShader(code.data,code.size,nullptr,p):E_FAIL;
        });
        out.ps=once(shaders.ps,dev,[&](ID3D11PixelShader** p){
            const auto code=detail::program(plant,type,true);
            return code.data?dev->CreatePixelShader(code.data,code.size,nullptr,p):E_FAIL;
        });
        return out;
    }
    // The resources of one draw, all of one generation. Everything here is
    // released by the caller's scope, after any lock.
    struct Lease {
        Trash trash;
        std::shared_ptr<Frame> frame;
        Record record; // empty on the immediate context
        uint64_t generation=0;
        size_t shots=0;
        bool ready=false;
    };
    void pin(Lease& l,Slot list,bool immediate){ // mx held
        l.generation=d.generation;
        if(!immediate)l.record=findRecord(list,true,&l.trash);
        const auto& b=l.record?*l.record:d.executed;
        l.shots=b.shots.size();
    }
    bool lease(Lease& l,ID3D11Device* dev,Slot list,const detail::Saved& s,bool pose,bool immediate) {
        const auto& sd=s.d;
        {
            std::lock_guard lock(mx);
            if(!attach(dev))return false;
            if(!d.frame || !d.frame->fits(s)) {
                resetImages(l.trash);
                auto next=std::make_shared<Frame>();
                next->width=sd.Width;next->height=sd.Height;
                next->samples=sd.SampleDesc.Count;next->quality=sd.SampleDesc.Quality;
                next->reverse=s.reverse;
                d.frame=std::move(next);
            }
            l.frame=d.frame;
            pin(l,list,immediate);
            l.ready=pose?l.frame->skinReady:l.frame->wallReady;
            if(pose?!!l.frame->poseTarget:!!l.frame->walls)return true;
        }
        D3D11_TEXTURE2D_DESC t{};
        t.Width=sd.Width;t.Height=sd.Height;
        t.ArraySize=t.MipLevels=1;t.SampleDesc=sd.SampleDesc;
        ComPtr<ID3D11Texture2D> tex;
        if(pose) {
            t.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;
            t.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11RenderTargetView> rtv;
            ComPtr<ID3D11ShaderResourceView> srv;
            if(FAILED(dev->CreateTexture2D(&t,nullptr,&tex)) ||
               FAILED(dev->CreateRenderTargetView(tex.Get(),nullptr,&rtv)) ||
               FAILED(dev->CreateShaderResourceView(tex.Get(),nullptr,&srv)))return false;
            std::lock_guard lock(mx);
            if(!l.frame->poseTarget){l.frame->poseTarget.Swap(rtv);l.frame->poseView.Swap(srv);}
            return true;
        }
        D3D11_DEPTH_STENCIL_VIEW_DESC native{};s.dsv->GetDesc(&native);
        t.Format=native.Format;
        t.BindFlags=D3D11_BIND_DEPTH_STENCIL;
        ComPtr<ID3D11DepthStencilView> dsv;
        if(FAILED(dev->CreateTexture2D(&t,nullptr,&tex)) ||
           FAILED(dev->CreateDepthStencilView(tex.Get(),nullptr,&dsv)))return false;
        std::lock_guard lock(mx);
        if(!l.frame->walls)l.frame->walls.Swap(dsv);
        return true;
    }
    // A deferred batch belongs to its recorder until Finish. The immediate
    // batch is shared, and a reset in between makes the draw worthless.
    template<class Fn> bool commit(Lease& l,Fn fn){
        std::lock_guard lock(mx);
        if(!l.record && l.generation!=d.generation)return false;
        fn(l.record?*l.record:d.executed);
        return true;
    }
    static bool key(ID3D11DeviceContext* ctx,detail::Pose& pose,UINT vs,UINT n,UINT first,INT base,
                    detail::Saved& saved,ID3D11Buffer* jitter) {
        ComPtr<ID3D11Buffer> vb,ib,cb[2],slot;
        UINT stride=0,offset=0,start=0;
        DXGI_FORMAT format{};
        ctx->IAGetVertexBuffers(0,1,&vb,&stride,&offset);
        ctx->IAGetIndexBuffer(&ib,&format,&start);
        if(!vb||!ib||!stride || (format!=DXGI_FORMAT_R16_UINT && format!=DXGI_FORMAT_R32_UINT))return false;
        ctx->VSGetConstantBuffers(12,1,&slot);ctx->VSGetConstantBuffers(13,1,&saved.b13);
        if(slot||(saved.b13 && saved.b13.Get()!=jitter))return false;
        ctx->VSGetConstantBuffers(0,1,&cb[0]);ctx->VSGetConstantBuffers(1,1,&cb[1]);
        if(!cb[0] || !cb[1] || uintptr_t(cb[0].Get())!=pose.cb || pose.offset%16)return false;
        D3D11_BUFFER_DESC desc{};cb[0]->GetDesc(&desc);
        if(desc.ByteWidth<pose.offset || desc.ByteWidth-pose.offset<pose.bytes)return false;
        ComPtr<ID3D11DeviceContext1> newer;
        if(SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&newer)))){
            UINT begin=0,count=0;
            ComPtr<ID3D11Buffer> current;
            newer->VSGetConstantBuffers1(0,1,&current,&begin,&count);
            if(current!=cb[0] || begin!=pose.offset/16 || count<pose.bytes/16)return false;
        }else if(pose.offset)return false;
        uint64_t hash=14695981039346656037ull;
        const uint64_t ids[]={uintptr_t(vb.Get()),uintptr_t(ib.Get()),uintptr_t(cb[1].Get()),
            vs,n,first,UINT(base),stride,offset,start,UINT(format)};
        for(auto id:ids)hash=(hash^id)*1099511628211ull;
        pose.key=hash;
        return hash!=0;
    }
    bool owns(const Snapshot& s) const { // mx held
        return s.valid && s.dsv && d.frame && !d.executed.conflict && d.executed.scene==uintptr_t(s.dsv.Get()) &&
            s.dsvWidth==d.frame->width && s.dsvHeight==d.frame->height && s.samples==d.frame->samples &&
            d.frame->reverse==(s.cam[31]>0);
    }
public:
    bool wallDraw(Slot list,ID3D11DeviceContext* ctx,ID3D11DepthStencilView* expected,UINT vs,UINT ps,
                  UINT n,UINT instances,UINT first,INT base,UINT firstInst){
        if(!list||!ctx||!expected||!n||n%3||!instances||!detail::wallPair(vs,ps))return false;
        detail::Saved s;
        if(!s.get(ctx,expected,false))return false;
        const auto dev=deviceOf(ctx);
        Lease l;
        if(!lease(l,dev.Get(),list,s,false,ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE))return false;
        const auto state=depthState(dev.Get(),false,false,s.reverse);
        if(!state || !l.ready)return false;
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(0,nullptr,l.frame->walls.Get(),
            0,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetDepthStencilState(state.Get(),0);
        ctx->OMSetBlendState(nullptr,nullptr,s.mask);
        ctx->PSSetShader(nullptr,nullptr,0);
        if(instances==1 && !firstInst)ctx->DrawIndexed(n,first,base);
        else ctx->DrawIndexedInstanced(n,instances,first,base,firstInst);
        s.restore(ctx,false);
        return commit(l,[&](Batch& b){b.set(uintptr_t(expected));b.wall=true;++d.wallDraws;});
    }
    // Copies the live VS bindings on the GPU and draws the motion of a Sim or
    // a plant from the pose the same geometry had in the last frame.
    bool gpuDraw(Slot list,ID3D11DeviceContext* ctx,ID3D11DepthStencilView* expected,UINT vs,UINT ps,
                 UINT n,UINT instances,UINT first,INT base,UINT firstInst,ID3D11Buffer* jitter,
                 bool plant,bool exact=false){
        if(!list||!ctx||!expected||!n||n%3||!instances)return false;
        const int type=plant?detail::windVariant(vs):int(ts4actors::tangentSkin(vs));
        if(plant?(type<0||!detail::windPair(vs,ps)):
           (instances!=1||firstInst||!detail::skinPair(vs,ps)))return false;
        detail::Saved saved;
        gpu::Bindings cb;
        if(!saved.get(ctx,expected,true,exact&&plant&&detail::grassLayout(type))||
           !cb.get(ctx,plant,plant&&detail::seasonGate(type)))return false;
        uint64_t geom=0;
        if(plant){
            ComPtr<ID3D11Buffer> b12;
            ctx->VSGetConstantBuffers(12,1,&b12);
            ctx->VSGetConstantBuffers(13,1,&saved.b13);
            if(b12||(saved.b13&&saved.b13.Get()!=jitter))return false;
        }else{
            detail::Pose binding;
            binding.cb=uintptr_t(cb.b0.Get());binding.offset=cb.first;binding.bytes=3008;
            if(!key(ctx,binding,vs,n,first,base,saved,jitter))return false;
            geom=binding.key;
        }
        ComPtr<ID3D11ShaderResourceView> occupied;
        ctx->VSGetShaderResources(gpu::slot,1,&occupied);
        if(occupied)return false;
        const auto dev=deviceOf(ctx);
        const bool immediate=ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE;
        Lease l;
        if(!lease(l,dev.Get(),list,saved,true,immediate))return false;
        const auto state=depthState(dev.Get(),true,exact,saved.reverse);
        const auto zero=zeroBuffer(dev.Get());
        if(!state||!zero)return false;
        auto& g=d.gpuHistory;
        const auto failed=[&]{std::lock_guard lock(mx);++g.failed;return false;};
        if(l.shots>=512)return failed();
        const auto group=gpu::History::group(geom,vs,ps,n,first,base,uintptr_t(expected),instances,firstInst);
        gpu::Issue q;
        if(!g.capture(dev.Get(),ctx,q,cb,group,plant,&mx))return false;
        const auto& bank=*q.bank;
        bool ready=false;
        if(!commit(l,[&](Batch& b){
            if(immediate)g.submit(q);
            b.shots.push_back(q);
            b.set(uintptr_t(expected));
            ready=l.frame->skinReady&&bank.ready;
        }))return false;
        // Even while allocating the new render target, preserve this frame's
        // actual geometry so the very next frame can already use its motion.
        if(!ready)return false;
        const auto pipe=pipeline(dev.Get(),plant,type);
        if(!pipe.vs||!pipe.ps)return failed();
        auto shift=jitter?jitter:zero.Get();
        ctx->VSSetConstantBuffers(12,1,&shift);
        ctx->VSSetShaderResources(gpu::slot,1,bank.view.GetAddressOf());
        ctx->VSSetShader(pipe.vs.Get(),nullptr,0);
        ctx->PSSetShader(pipe.ps.Get(),nullptr,0);
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,l.frame->poseTarget.GetAddressOf(),saved.dsv.Get(),
            1,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetDepthStencilState(state.Get(),0);
        ctx->OMSetBlendState(nullptr,nullptr,saved.mask);
        if(instances==1&&!firstInst)ctx->DrawIndexed(n,first,base);
        else ctx->DrawIndexedInstanced(n,instances,first,base,firstInst);
        ID3D11ShaderResourceView* empty=nullptr;
        ctx->VSSetShaderResources(gpu::slot,1,&empty);
        saved.restore(ctx,true);
        return commit(l,[&](Batch& b){
            b.skin=true;
            ++g.replayed;
            if(!plant){b.actor=true;++d.poseDraws;}
        });
    }

    // c is either the destination command-list token (imm == nullptr) or
    // the immediate context before ExecuteCommandList.
    void transfer(Slot c,Slot sc,ID3D11DeviceContext* imm){
        if(c==sc || !c || !sc)return;
        if(!imm) {
            std::lock_guard lock(recordsMx);
            unlink(c);
            if(auto node=records.extract(sc);!node.empty()){
                node.key()=c;
                records.insert(std::move(node));
            }
            return;
        }
        if(imm->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
        const auto dev=deviceOf(imm);
        Trash trash;
        Record record;
        {
            std::lock_guard lock(mx);
            record=findRecord(sc,false,&trash);
            // Draws of an older generation went into targets nobody reads.
            if(!record || !attach(dev.Get()) || record->generation!=d.generation)return;
            const auto& q=*record;
            if(q.scene)d.executed.set(q.scene);
            d.executed.conflict|=q.conflict;
            d.executed.wall|=q.wall;
            d.executed.skin|=q.skin;
            d.executed.actor|=q.actor;
            for(const auto& issue:q.shots)d.gpuHistory.submit(issue);
        }
    }
    void reset(Slot c){
        std::lock_guard lock(recordsMx);
        unlink(c);
    }
    // The results below stay valid until the next call on the immediate
    // thread. A recorder can retire the skin target at any time, so that one
    // is returned with its own reference.
    ID3D11ShaderResourceView* resolve(ID3D11DeviceContext* ctx,const Snapshot& snap) {
        if(!ctx || !snap.valid || !snap.dsv)return nullptr;
        const auto dev=deviceOf(ctx);
        {
            std::lock_guard lock(mx);
            if(!attach(dev.Get()))return nullptr;
        }
        auto raw=reader.rawDepth.resolve(ctx,snap.dsv.Get(),snap.cam[31]>0);
        auto result=reader.rawCrop.apply(ctx,raw,snap);
        if(result){std::lock_guard lock(mx);++d.rawFrames;}
        return result;
    }
    ID3D11ShaderResourceView* wallDepth(ID3D11DeviceContext* ctx,const Snapshot& snap){
        if(!ctx)return nullptr;
        const auto dev=deviceOf(ctx);
        std::shared_ptr<Frame> frame;
        {
            std::lock_guard lock(mx);
            if(!owns(snap) || !d.frame->wallReady || !d.executed.wall || !attach(dev.Get()))return nullptr;
            frame=d.frame;
        }
        auto mask=reader.wallDepth.resolve(ctx,frame->walls.Get(),frame->reverse);
        auto result=reader.wallCrop.apply(ctx,mask,snap);
        if(result){std::lock_guard lock(mx);++d.wallFrames;}
        return result;
    }
    ComPtr<ID3D11ShaderResourceView> skin(ID3D11DeviceContext* ctx,const Snapshot& snap,bool* actor=nullptr){
        if(actor)*actor=false;
        if(!ctx)return {};
        const auto dev=deviceOf(ctx);
        std::shared_ptr<Frame> frame;
        bool person=false;
        {
            std::lock_guard lock(mx);
            if(!owns(snap) || !d.frame->skinReady || !d.executed.skin || !attach(dev.Get()))return {};
            frame=d.frame;person=d.executed.actor;
        }
        ComPtr<ID3D11ShaderResourceView> result=reader.skinCrop.apply(ctx,frame->poseView.Get(),snap);
        if(actor&&result)*actor=person;
        if(result){std::lock_guard lock(mx);++d.poseFrames;}
        return result;
    }
    void finish(ID3D11DeviceContext* ctx){
        const auto dev=ctx?deviceOf(ctx):ComPtr<ID3D11Device>{};
        const bool immediate=ctx&&ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE;
        Trash trash;
        gpu::History::Rotation tables;
        std::shared_ptr<Frame> frame;
        bool walls=false,skins=false;
        {
            std::lock_guard lock(mx);
            findRecord(nullptr,false,&trash);
            if(!immediate || !d.device || !dev)return;
            // A recorder of the previous session can attach its device after
            // clear(). The immediate context decides which one is current.
            if(d.device!=dev){renew(trash,dev.Get());return;}
            frame=d.frame;
            if(frame) {
                walls=frame->walls && (!frame->wallReady||d.executed.wall);
                skins=frame->poseTarget && (!frame->skinReady||d.executed.skin);
                frame->wallReady|=walls;frame->skinReady|=skins;
            }
            d.gpuHistory.rotate(d.executed.conflict,tables);
            recycle(d.executed,trash);d.executed={};
        }
        // Lists recorded from now on see the ready flags. They can only be
        // executed by this thread, after the clears and copies below.
        if(walls)ctx->ClearDepthStencilView(frame->walls.Get(),D3D11_CLEAR_DEPTH,frame->reverse?0.f:1.f,0);
        if(skins){
            const float zero[4]{};
            ctx->ClearRenderTargetView(frame->poseTarget.Get(),zero);
        }
        gpu::History::publish(ctx,tables);
    }
    void clear(){
        reader={};
        Trash trash;
        std::lock_guard lock(mx);
        renew(trash);
    }
    void report(FILE* f)const{
        if(!f)return;
        std::string text;
        {
            std::lock_guard lock(mx);
            char line[512];
            const auto* frame=d.frame.get();
            std::snprintf(line,sizeof(line),"TS4MV Z%ux%ux%u raw=%llu wall_draw=%llu wall_frame=%llu pose_draw=%llu pose_frame=%llu\n",
                frame?frame->width:0,frame?frame->height:0,frame?frame->samples:0,d.rawFrames,d.wallDraws,d.wallFrames,d.poseDraws,d.poseFrames);
            text=line;
            d.gpuHistory.report(text);
        }
        std::fputs(text.c_str(),f);
    }
};
} // ts4motion
