#pragma once
// Call without an outer lock. Only bookkeeping is serialized. D3D calls,
// COM reference changes and final destruction run outside that lock. A
// deferred draw pins a particular generation through its complete replay.
#include <memory>
#include <mutex>
#include <d3d11_1.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include "weather.h"

namespace ts4dxr::native {
class Capture {
    template<typename T> using Ptr=Microsoft::WRL::ComPtr<T>;
    enum Family : unsigned { None, Floor, Wall, Counter, Cutout, Phong, Road, Ground, Trim, OutsideFloor, OutsideWall, Count };
    struct Inputs {Family family;UINT rows;bool dirty=false;UINT mapSlot=0;const WeatherProgram* weather=nullptr;};
    static Inputs classify(UINT vs,UINT ps) noexcept {
        if (vs==0x1ab8cd6cu && ps==0xe78e97fau) return {Floor,13};
        if (vs==0xcea485bcu && ps==0x1dc5c89eu) return {Wall,13};
        if (vs==0x05a7b3deu && (ps==0x7cedb523u||ps==0xf61a8feeu)) return {Counter,14};
        if (vs==0x13d0800bu && (ps==0x954cb477u||ps==0x08fdf768u)) return {Cutout,14};
        if (vs==0x4e5bb1a0u && ps==0x284540c5u) return {Phong,204};
        if (vs==0x7536992du && ps==0x417bb1deu) return {Phong,24};
        if (vs==0xb4978cf7u && (ps==0xb3bb2916u||ps==0x16f930eeu)) return {Phong,23};
        if (vs==0x5f3c4329u && (ps==0x5b242887u||ps==0x1ec08261u)) return {Phong,203};
        if (vs==0x0cc38fa0u && (ps==0x05b6b432u||ps==0x34df9244u)) return {Phong,23,true};
        if (vs==0x0e72da0fu && (ps==0x43873bdau||ps==0x53d266d1u)) return {Phong,203,true};
        if (vs==0x900d7167u && ps==0xebdc1ed6u) return {Road,13};
        if (vs==0xdee4a4a5u && ps==0x0b58ccebu) return {Trim,13};
        if (vs==0x51cafc9au && ps==0xfecef4c1u) return {OutsideFloor,13};
        if (vs==0x06324df5u && ps==0xa771ae3eu) return {OutsideWall,13};
        if (vs==0x861a4265u) {
            if (ps==0x6ea0d3a0u) return {Ground,13,false,6};
            if (ps==0x05408cc8u) return {Ground,13,false,9};
            if (ps==0x544a4ffcu) return {Ground,13,false,11};
            if (ps==0xe0f59ec3u) return {Ground,13,false,13};
        }
        if (const auto* w=weatherProgram(vs,ps)) return {w->road?Road:Ground,w->b0Rows,false,0,w};
        return {};
    }

    struct Resources {
        Ptr<ID3D11Texture2D> image;
        Ptr<ID3D11RenderTargetView> target;
        // Light without the sun, only while a lamp of the lot is on.
        Ptr<ID3D11Texture2D> room;
        Ptr<ID3D11RenderTargetView> roomTarget;
        UINT w{},h{};
    };
    struct Counts {
        uint64_t clears{},delivered{},valid{},missing{},conflicts{},failed{};
        uint64_t executions{},activeFrames{},exhausted{},obsolete{};
        uint64_t draws[Count]{};
    } stats;
    std::mutex guard;
    std::shared_ptr<Resources> live;
    uint64_t revision=0;
    bool enabled=false,overflow=false;
    bool wantRoom=false,roomFailed=false;

    // Recording can lead execution by one or more Presents. Only a submitted
    // command list is evidence of a write to the current frame. The immutable
    // list keeps its mark until reset so executing it again also counts.
    enum : UINT { Written=1, Conflict=2 };
    struct List {const void* key{};UINT flags{};};
    std::array<List,512> lists{};
    size_t used=0;
    UINT submitted=0;
    size_t find(const void* key) const noexcept {
        for (size_t i=0;i<used;++i) if (lists[i].key==key) return i;
        return used;
    }
    void forget(const void* key) noexcept {
        auto i=find(key);
        if (i<used) lists[i]=lists[--used];
    }
    void note(bool immediate,const void* key,UINT flags) noexcept {
        // The keyless overload is for synchronous standalone replay fixtures.
        if (!key||immediate) {
            submitted|=flags;
            return;
        }
        size_t i=find(key);
        if (i<used) {lists[i].flags|=flags;return;}
        if (used<lists.size()) lists[used++]={key,flags};
        else if (!overflow) {overflow=true;++stats.exhausted;}
    }
    void retire(std::shared_ptr<Resources>& retired) noexcept {
        used=0;submitted=0;overflow=false;
        retired.swap(live);
    }
    static std::shared_ptr<Resources> create(ID3D11DeviceContext* ctx,UINT width,UINT height,bool withRoom) noexcept try {
        Ptr<ID3D11Device> d;
        ctx->GetDevice(&d);
        D3D11_TEXTURE2D_DESC t{};
        t.Width=width;t.Height=height;t.ArraySize=t.MipLevels=t.SampleDesc.Count=1;
        t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;t.BindFlags=D3D11_BIND_RENDER_TARGET;
        auto out=std::make_shared<Resources>();
        if (!d || FAILED(d->CreateTexture2D(&t,nullptr,&out->image)) ||
            FAILED(d->CreateRenderTargetView(out->image.Get(),nullptr,&out->target))) return {};
        if (withRoom) {
            t.Format=DXGI_FORMAT_R11G11B10_FLOAT;
            // Optional. The lamp shadows have an estimate without it.
            if (FAILED(d->CreateTexture2D(&t,nullptr,&out->room)) ||
                FAILED(d->CreateRenderTargetView(out->room.Get(),nullptr,&out->roomTarget))) {
                out->room.Reset();out->roomTarget.Reset();
            }
        }
        out->w=width;out->h=height;
        return out;
    } catch (const std::bad_alloc&) {return {};}

    // Validate the actual inputs of this program only. Incomplete bindings
    // choose a blank second output while retaining the original material PS.
    static bool inputs(ID3D11DeviceContext* ctx,Inputs src) noexcept {
        Ptr<ID3D11DeviceContext1> modern;
        ctx->QueryInterface(IID_PPV_ARGS(&modern));
        const auto family=src.family;
        if (!weatherConstants(ctx,modern.Get(),7,family>=Road?9u:5u) ||
            !weatherConstants(ctx,modern.Get(),0,src.rows)) return false;
        if (const auto* w=src.weather) {
            // MaterialCapture already validated all MRT0 inputs, including
            // the weather buffer. Only check resources added for lighting.
            return weatherViews(ctx,w->lightingTex,w->lightingSam,w->optionalTex);
        }
        unsigned tex=0,sam=0;
        switch (family) {
            case Trim:
            case Floor:   tex=0x017u;sam=0x02bu;break; // t0,1,2,4      s0,1,3,5
            case OutsideWall:
            case Wall:    tex=0x01eu;sam=0x02eu;break; // t1,2,3,4      s1,2,3,5
            case Counter: tex=0x0bfu;sam=0x0bfu;break; // t0..5,7       s0..5,7
            case Cutout:  tex=0x17fu;sam=0x17fu;break; // t0..6,8       s0..6,8
            case Phong:   tex=src.dirty?0x013u:0x00bu;sam=src.dirty?0x029u:0x025u;break;
            case Road:    tex=0x02bu;sam=0x035u;break; // t0,1,3,5      s0,2,4,5
            case OutsideFloor: tex=0x027u;sam=0x033u;break;
            case Ground:  tex=0x007u|(1u<<src.mapSlot);sam=0x023u|(1u<<src.mapSlot);break;
            default: return false;
        }
        // Front and Mirror can bind no procedural light map at t5. D3D11
        // returns zero in both programs, but a resource of the wrong type
        // still fails validation.
        return weatherViews(ctx,tex,sam,family==Road?1u<<5:0u);
    }
public:
    class Binding {
        friend class Capture;
        std::shared_ptr<Resources> pinned;
        Family family=None;
        bool immediate=false,checked=false,withRoom=false;
    public:
        ID3D11RenderTargetView* target() const noexcept {return pinned?pinned->target.Get():nullptr;}
        ID3D11RenderTargetView* room() const noexcept {return pinned&&withRoom?pinned->roomTarget.Get():nullptr;}
        bool hasInputs() const noexcept {return checked;}
    };
    void resetList(const void* key) noexcept {std::lock_guard lock(guard);forget(key);}
    void transferList(const void* dest,const void* source,bool execute) noexcept {
        std::lock_guard lock(guard);
        if (!live||!dest||!source||dest==source) return;
        if (!execute) forget(dest);
        size_t i=find(source);
        if (i==used) return;
        if (execute) {submitted|=lists[i].flags;++stats.executions;}
        else lists[i].key=dest;
    }
    void present(ID3D11DeviceContext* ctx,bool use,UINT width,UINT height,bool lampRoom=false) noexcept {
        std::shared_ptr<Resources> active,retired;
        bool clear=false,withRoom=false;
        uint64_t ticket;
        {
            std::lock_guard lock(guard);
            ticket=++revision;
            enabled=ctx&&use&&width&&height;
            if (!enabled) {retire(retired);return;}
            if (submitted==Written) ++stats.activeFrames;
            clear=(submitted&Written)!=0;
            submitted=0;
            // The target stays with its generation after the last lamp went
            // out. Only the first lamp of a lot starts a new one.
            wantRoom=lampRoom;
            withRoom=lampRoom||(live&&live->roomTarget);
            const bool grow=live&&lampRoom&&!live->roomTarget&&!roomFailed;
            if (overflow||grow||(live&&(live->w!=width||live->h!=height))) retire(retired);
            active=live;
        }
        const bool fresh=!active;
        if (fresh) active=create(ctx,width,height,withRoom);
        // No valid submission leaves a zero target; no upload or extra clear
        // is needed. A draw in a new scene can still use it immediately.
        if (active&&(fresh||clear)) {
            constexpr float blank[4]{};
            ctx->ClearRenderTargetView(active->target.Get(),blank);
            if (active->roomTarget) ctx->ClearRenderTargetView(active->roomTarget.Get(),blank);
        }
        {
            std::lock_guard lock(guard);
            if (ticket!=revision) return;
            if (!active) {++stats.failed;return;}
            if (fresh&&withRoom&&!active->roomTarget) roomFailed=true;
            if (fresh) live.swap(active);
            if (fresh||clear) ++stats.clears;
        }
    }

    Binding acquire(ID3D11DeviceContext* ctx,UINT vs,UINT ps,const void* key,UINT w=0,UINT h=0) noexcept {
        Binding result;
        {
            std::lock_guard lock(guard);
            if (!live||!ctx||overflow||(w&&live->w!=w)||(h&&live->h!=h)) return {};
            result.pinned=live;
            result.withRoom=wantRoom&&live->roomTarget;
        }
        const auto src=classify(vs,ps);
        result.family=src.family;
        result.immediate=ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE;
        // RTV1 cannot overlap a live game UAV. Fall back for this execution.
        Ptr<ID3D11UnorderedAccessView> uav,second;
        ctx->OMGetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,1,1,&uav);
        if (result.withRoom&&!uav) {
            ctx->OMGetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,2,1,&second);
            if (second) result.withRoom=false;
        }
        if (uav) {
            std::lock_guard lock(guard);
            if (live==result.pinned) {++stats.conflicts;note(result.immediate,key,Conflict);}
            return {};
        }
        result.checked=src.family!=None&&inputs(ctx,src);
        if (!result.checked&&src.family!=None) {
            std::lock_guard lock(guard);
            ++stats.missing;
        }
        return result;
    }
    void record(const Binding& binding,const void* key) noexcept {
        if (!binding.checked) return;
        std::lock_guard lock(guard);
        if (live!=binding.pinned) {++stats.obsolete;return;}
        ++stats.valid;++stats.draws[binding.family];
        note(binding.immediate,key,Written);
    }
    // Consumed on the immediate thread before its next Present or reset.
    ID3D11Texture2D* texture(UINT width,UINT height) noexcept {
        std::lock_guard lock(guard);
        if (submitted!=Written||!live||overflow||live->w<width||live->h<height||!width||!height) return nullptr;
        ++stats.delivered;return live->image.Get();
    }
    // Same frame and same draws as texture(). Null before the first lamp.
    ID3D11Texture2D* room(UINT width,UINT height) noexcept {
        std::lock_guard lock(guard);
        if (submitted!=Written||!live||!wantRoom||overflow||live->w<width||live->h<height||!width||!height) return nullptr;
        return live->room.Get();
    }
    void report(FILE* fp) noexcept {
        if (!fp) return;
        Counts s;
        UINT w=0,h=0;bool on;
        size_t pending;
        {
            std::lock_guard lock(guard);
            s=stats;on=enabled;pending=used;
            if (live) {w=live->w;h=live->h;}
        }
        std::fprintf(fp,"nativeLight size=%ux%u enabled=%d armed=%d clears=%llu published=%llu draws=%llu floor=%llu wall=%llu counter=%llu cutout=%llu phong=%llu missing=%llu uavConflict=%llu errors=%llu road=%llu ground=%llu trim=%llu extFloor=%llu extWall=%llu executed=%llu activeFrames=%llu pending=%zu exhausted=%llu obsolete=%llu\n",
            w,h,int(on),int(w!=0),s.clears,s.delivered,s.valid,s.draws[Floor],s.draws[Wall],
            s.draws[Counter],s.draws[Cutout],s.draws[Phong],s.missing,s.conflicts,s.failed,
            s.draws[Road],s.draws[Ground],s.draws[Trim],s.draws[OutsideFloor],s.draws[OutsideWall],
            s.executions,s.activeFrames,pending,s.exhausted,s.obsolete);
    }
    void reset() noexcept {
        std::shared_ptr<Resources> retired;
        std::lock_guard lock(guard);
        ++revision;enabled=false;stats={};
        retire(retired);
    }
};
} // namespace ts4dxr::native
