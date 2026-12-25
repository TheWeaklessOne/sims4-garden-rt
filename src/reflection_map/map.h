#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

// The game draws what a pool or a pond reflects into a small target, 1024x512
// without antialiasing. On a 2560x1440 screen one of its texels covers about
// 2.5x2.8 pixels, so window frames and pool edges arrive as coarse steps that
// no later pass can undo. The same draws go into a larger multisampled target
// here and the water reads its resolved copy.
//
// The source is recognised by its consumer. A water shader names the texture
// it samples, and only that texture is replaced, from a later frame on. The
// target of the game keeps its last content and is never resized.
namespace ts4map {
using Microsoft::WRL::ComPtr;

constexpr unsigned waterPS=0xb34948f3u; // pond and ocean
constexpr unsigned copyPS=0xe654386fu;  // plain copy, reads any picture as t0
// Where a shader reads the reflection. Found in every recorded frame of the game.
struct Reader { unsigned ps;UINT slot; };
constexpr Reader readers[]={{waterPS,2},{0x4b75227cu,5},{0xaa15e0e1u,3},{copyPS,0}}; // pool, then rain on water
constexpr const Reader* reader(unsigned ps) noexcept {
    for (auto& r:readers) if (r.ps==ps) return &r;
    return nullptr;
}

inline bool same(const D3D11_VIEWPORT& a,const D3D11_VIEWPORT& b) noexcept {
    return a.TopLeftX==b.TopLeftX && a.TopLeftY==b.TopLeftY && a.Width==b.Width && a.Height==b.Height &&
           a.MinDepth==b.MinDepth && a.MaxDepth==b.MaxDepth;
}
inline bool same(const D3D11_RECT& a,const D3D11_RECT& b) noexcept {
    return a.left==b.left && a.top==b.top && a.right==b.right && a.bottom==b.bottom;
}

class Map {
    struct Source {
        const void* id=nullptr; // compared only, never dereferenced
        UINT w=0,h=0;
        DXGI_FORMAT format=DXGI_FORMAT_UNKNOWN;
        bool operator==(const Source&) const=default;
    };
    struct Set {
        Source source;
        UINT scale=1,samples=1;
        uint64_t since=0;
        std::atomic<const void*> depthId{};
        ComPtr<ID3D11Texture2D> color,flat;
        ComPtr<ID3D11RenderTargetView> target;
        ComPtr<ID3D11DepthStencilView> depth;
        ComPtr<ID3D11ShaderResourceView> view;
    };
    using SetPtr=std::shared_ptr<Set>;
    struct List {
        SetPtr set;           // set while the game believes its own target is bound
        bool dirty=false;     // something was drawn since the last resolve
        bool viewport=false,scissor=false;
        D3D11_VIEWPORT gameView{},ourView{};
        D3D11_RECT gameRect{},ourRect{};
    };
    std::atomic<SetPtr> current;
    std::atomic_bool armed{};
    std::mutex mx; // guards the two members below, no D3D11 call is made under it
    std::unordered_map<const void*,std::shared_ptr<List>> lists;
    Source wanted,failed;
    std::atomic<uint64_t> frame{},used{};
    std::atomic_uint passes{},draws{},resolves{},reads{},clears{},errors{};

    static bool describe(ID3D11View* view,Source& s) {
        if (!view) return false;
        ComPtr<ID3D11Resource> r;
        ComPtr<ID3D11Texture2D> t;
        view->GetResource(&r);
        if (!r || FAILED(r.As(&t))) return false;
        D3D11_TEXTURE2D_DESC d{};
        t->GetDesc(&d);
        if (d.ArraySize!=1 || d.MipLevels!=1 || d.SampleDesc.Count!=1) return false;
        s={static_cast<ID3D11Resource*>(t.Get()),d.Width,d.Height,d.Format};
        return true;
    }
    static const void* identity(ID3D11View* view) {
        ComPtr<ID3D11Resource> r;
        if (view) view->GetResource(&r);
        return r.Get();
    }
    std::shared_ptr<List> list(const void* key,bool create) {
        // One thread records one list at a time, and most draws ask for the same one.
        struct Cached { const void* owner{};const void* key{};std::weak_ptr<List> value; };
        static thread_local Cached cached;
        if (cached.owner==this && cached.key==key) if (auto l=cached.value.lock()) return l;
        std::lock_guard lock(mx);
        auto it=lists.find(key);
        if (it==lists.end()) {
            if (!create) return {};
            it=lists.emplace(key,std::make_shared<List>()).first;
        }
        cached={this,key,it->second};
        return it->second;
    }
    void resolve(ID3D11DeviceContext* c,List& l) {
        if (!l.dirty) return;
        l.dirty=false;
        c->ResolveSubresource(l.set->flat.Get(),0,l.set->color.Get(),0,l.set->source.format);
        ++resolves;
    }
    // Give the viewport back when the game leaves the pass. It skips a call that
    // repeats its own last value, and the next pass can have the same size.
    void leave(ID3D11DeviceContext* c,List& l) {
        if (!l.set) return;
        resolve(c,l);
        if (l.viewport) {
            UINT n=1;D3D11_VIEWPORT v{};
            c->RSGetViewports(&n,&v);
            if (n==1 && same(v,l.ourView)) c->RSSetViewports(1,&l.gameView);
        }
        if (l.scissor) {
            UINT n=1;D3D11_RECT r{};
            c->RSGetScissorRects(&n,&r);
            if (n==1 && same(r,l.ourRect)) c->RSSetScissorRects(1,&l.gameRect);
        }
        l.viewport=l.scissor=false;
        l.set.reset();
    }
    SetPtr build(ID3D11Device* d,const Source& s,UINT screenW) {
        if (!d || (s.format!=DXGI_FORMAT_B8G8R8A8_UNORM && s.format!=DXGI_FORMAT_R8G8B8A8_UNORM)) return {};
        auto set=std::make_shared<Set>();
        set->source=s;
        while (set->scale<4 && s.w*set->scale*2<=2048 && s.w*set->scale<screenW*7/10) set->scale*=2;
        UINT q=0;
        set->samples=4;
        while (set->samples>1 && (FAILED(d->CheckMultisampleQualityLevels(s.format,set->samples,&q)) || !q)) set->samples/=2;
        if (set->samples<2) return {}; // ResolveSubresource needs a multisampled source
        D3D11_TEXTURE2D_DESC t{};
        t.Width=s.w*set->scale;t.Height=s.h*set->scale;t.MipLevels=t.ArraySize=1;
        t.Format=s.format;t.SampleDesc={set->samples,0};
        t.BindFlags=D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> z;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&set->color)) ||
            FAILED(d->CreateRenderTargetView(set->color.Get(),nullptr,&set->target))) return {};
        t.Format=DXGI_FORMAT_D24_UNORM_S8_UINT;t.BindFlags=D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&z)) ||
            FAILED(d->CreateDepthStencilView(z.Get(),nullptr,&set->depth))) return {};
        t.Format=s.format;t.SampleDesc={1,0};t.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&set->flat)) ||
            FAILED(d->CreateShaderResourceView(set->flat.Get(),nullptr,&set->view))) return {};
        return set;
    }
public:
    // After OMSetRenderTargets of the game.
    void targets(const void* key,ID3D11DeviceContext* c,UINT count,ID3D11RenderTargetView* color,
                 ID3D11DepthStencilView* depth) {
        if (!armed.load(std::memory_order_acquire)) return;
        auto l=list(key,false);
        auto set=current.load();
        const bool ours=set && count==1 && color && depth && identity(color)==set->source.id;
        Source s;
        D3D11_DEPTH_STENCIL_VIEW_DESC z{};
        if (ours) depth->GetDesc(&z);
        if (ours && z.Format==DXGI_FORMAT_D24_UNORM_S8_UINT && describe(color,s) && s==set->source) {
            if (!l) l=list(key,true);
            if (l->set!=set) { leave(c,*l);l->set=set;++passes; }
            set->depthId=identity(depth);
            auto* rt=set->target.Get();
            c->OMSetRenderTargets(1,&rt,set->depth.Get());
        } else if (l) leave(c,*l);
    }
    // True means that the game must not clear its own target. It would lose the
    // last picture, which the water still reads while the first lists catch up.
    bool clearColor(ID3D11DeviceContext* c,ID3D11RenderTargetView* view,const float* value) {
        if (!armed.load(std::memory_order_acquire) || !value) return false;
        auto set=current.load();
        if (!set || identity(view)!=set->source.id) return false;
        c->ClearRenderTargetView(set->target.Get(),value);++clears;
        return true;
    }
    void clearDepth(ID3D11DeviceContext* c,ID3D11DepthStencilView* view,const float* depth,const uint8_t* stencil) {
        if (!armed.load(std::memory_order_acquire) || (!depth && !stencil)) return;
        auto set=current.load();
        if (!set || identity(view)!=set->depthId.load()) return;
        c->ClearDepthStencilView(set->depth.Get(),(depth?D3D11_CLEAR_DEPTH:0u)|(stencil?D3D11_CLEAR_STENCIL:0u),
                                 depth?*depth:0.f,stencil?*stencil:0);
        ++clears;
    }
    // Before every draw. The game may set its viewport before or after the target.
    void draw(const void* key,ID3D11DeviceContext* c,unsigned ps) {
        if (!enabled) return;
        if (auto* r=reader(ps)) read(c,*r);
        if (!armed.load(std::memory_order_acquire)) return;
        auto l=list(key,false);
        if (!l || !l->set) return;
        const float k=float(l->set->scale);
        UINT n=1;D3D11_VIEWPORT v{};
        c->RSGetViewports(&n,&v);
        if (n==1 && !(l->viewport && same(v,l->ourView))) {
            l->gameView=v;
            v.TopLeftX*=k;v.TopLeftY*=k;v.Width*=k;v.Height*=k;
            l->ourView=v;l->viewport=true;
            c->RSSetViewports(1,&v);
        }
        n=1;D3D11_RECT r{};
        c->RSGetScissorRects(&n,&r);
        if (n==1 && !(l->scissor && same(r,l->ourRect))) {
            const LONG q=LONG(l->set->scale);
            l->gameRect=r;
            l->ourRect={r.left*q,r.top*q,r.right*q,r.bottom*q};l->scissor=true;
            c->RSSetScissorRects(1,&l->ourRect);
        }
        l->dirty=true;++draws;
    }
    // Before the list is closed. The pass normally ends together with its list.
    void finish(const void* key,ID3D11DeviceContext* c) {
        auto l=list(key,false);
        if (l) leave(c,*l);
    }
    void reset(const void* key) {
        std::shared_ptr<List> old;
        std::lock_guard lock(mx);
        auto it=lists.find(key);
        if (it!=lists.end()) { old=std::move(it->second);lists.erase(it); }
    }
    // On the immediate context after the frame was shown.
    void present(ID3D11DeviceContext* c,uint64_t f,bool on,UINT screenW) {
        frame=f;enabled=on;
        auto set=current.load();
        if (!on) {
            if (set) { armed=false;current.store({}); }
            std::lock_guard lock(mx);
            wanted=failed={};
            return;
        }
        // No water for ten seconds. The memory goes back and the pass is the game's again.
        if (set && f>used.load()+600) {
            armed=false;current.store({});
            std::lock_guard lock(mx);
            wanted={};
            return;
        }
        Source next;
        {
            std::lock_guard lock(mx);
            next=wanted;
            // Two waters with a target each must not take turns in rebuilding ours.
            if (set && used.load()+8>f) return;
            if (!next.id || next==failed || (set && set->source==next)) return;
        }
        ComPtr<ID3D11Device> d;
        c->GetDevice(&d);
        armed=false;current.store({});
        auto made=build(d.Get(),next,screenW);
        if (!made) {
            ++errors;
            std::lock_guard lock(mx);
            failed=next;
            return;
        }
        made->since=f;used=f;
        const float black[4]{};
        c->ClearRenderTargetView(made->target.Get(),black);
        current.store(std::move(made));
        armed.store(true,std::memory_order_release);
    }
    void clear() {
        armed=false;enabled=false;
        current.store({});
        decltype(lists) old;
        std::lock_guard lock(mx);
        old.swap(lists);wanted=failed={};
    }
    void report(FILE* f) {
        auto set=current.load();
        std::fprintf(f,"waterMap enabled=%d armed=%d source=%ux%u scale=%u samples=%u passes=%u draws=%u resolves=%u reads=%u clears=%u errors=%u\n",
            int(enabled.load()),int(armed.load()),set?set->source.w:0,set?set->source.h:0,set?set->scale:0,set?set->samples:0,
            passes.load(),draws.load(),resolves.load(),reads.load(),clears.load(),errors.load());
    }
private:
    std::atomic_bool enabled{};
    // Lists of two frames may be recorded ahead of the presentation. For that long
    // the water keeps the previous picture of the game.
    static constexpr uint64_t lead=2;
    void read(ID3D11DeviceContext* c,const Reader& by) {
        const UINT slot=by.slot;
        ComPtr<ID3D11ShaderResourceView> view;
        c->PSGetShaderResources(slot,1,&view);
        auto set=current.load();
        if (!view) return;
        if (set && view==set->view) { used=frame.load();return; }
        if (set && identity(view.Get())==set->source.id) {
            used=frame.load();
            if (frame.load()>=set->since+lead) {
                auto* v=set->view.Get();
                // The game does not know about this binding and has no need to.
                // Every shader that reads its picture has to read ours.
                c->PSSetShaderResources(slot,1,&v);++reads;
            }
            return;
        }
        if (by.ps==copyPS) return;
        Source s;
        if (!describe(view.Get(),s) || s.w<64 || s.h<64 || s.w>2048) return;
        std::lock_guard lock(mx);
        wanted=s;
    }
};
} // namespace ts4map
