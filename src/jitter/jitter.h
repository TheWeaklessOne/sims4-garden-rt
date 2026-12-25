#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>
#include <reshade.hpp>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <unordered_map>
#include "patch.h"
#include "roles.h"

namespace ts4jitter {
using Microsoft::WRL::ComPtr;

// The game draws the world of a mirror into the color and depth targets of the
// main view. FlatMirror first marks its own pixels in the stencil, a second quad
// clears their depth, then every draw of the reflected world passes only where
// the mark is. The closing quad takes the mark away. All of that is visible in
// the state of each single draw, for any number of mirrors, with or without a
// sky and in any split over command lists. The glass has several pixel shaders
// (ad1ccfd0, 8675373c in the bath house), so only its vertex shader is named.
struct Mirror {
    enum Part { World, Reflected, Closing };
    // Bits 64 and 128 are flags of the main view and may come on top of the mark.
    static constexpr UINT mark = 63;
    static Part part(bool plane, const D3D11_DEPTH_STENCIL_DESC& d, UINT ref, float minDepth) noexcept {
        const bool limited = d.StencilEnable && (ref & d.StencilReadMask & mark) &&
            (d.FrontFace.StencilFunc==D3D11_COMPARISON_EQUAL || d.BackFace.StencilFunc==D3D11_COMPARISON_EQUAL);
        if (!limited) return World;
        if (!plane) return Reflected;
        if (minDepth==1) return World; // clears the depth, has no surface
        return d.FrontFace.StencilPassOp==D3D11_STENCIL_OP_ZERO || d.BackFace.StencilPassOp==D3D11_STENCIL_OP_ZERO
            ? Closing : Reflected;
    }
    static Part read(ID3D11DeviceContext* c, unsigned vs, unsigned ps) noexcept {
        if (ps==0xb253ed43u) return World; // HUD
        ComPtr<ID3D11DepthStencilState> state;
        UINT ref=0;
        c->OMGetDepthStencilState(&state,&ref);
        if (!state || !(ref & mark)) return World;
        D3D11_DEPTH_STENCIL_DESC d{};
        state->GetDesc(&d);
        const bool plane = vs==0x19f451e8u;
        UINT count=1;
        D3D11_VIEWPORT vp{};
        if (plane) c->RSGetViewports(&count,&vp);
        return part(plane,d,ref,vp.MinDepth);
    }
};

// A scope owns only VS and its private slot. Never rely on callers to
// restore them manually after an early return or an unavailable PS patch.
class Scope {
    static constexpr UINT slot = 13;
    uint64_t id;
    bool mirrorView=false;
    ID3D11DeviceContext* ctx = nullptr;
    ID3D11Buffer* boundOffsets = nullptr; // held on b13 for this scope
    ComPtr<ID3D11DeviceContext1> extended;
    ComPtr<ID3D11VertexShader> original;
    ComPtr<ID3D11Buffer> old;
    UINT first = 0, count = 0;
public:
    explicit Scope(uint64_t orig, bool reflected=false) noexcept : id(orig), mirrorView(reflected) {}
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    template<class OnBind>
    Scope(ID3D11DeviceContext* c, uint64_t orig, ID3D11VertexShader* shader, ID3D11Buffer* cb,
          std::atomic_uint& bound, std::atomic_uint& mismatches, OnBind onBind, bool reflected=false) noexcept
        : id(orig), mirrorView(reflected) {
        UINT classes = 0;
        c->VSGetShader(&original,nullptr,&classes);
        if (!original || classes || reinterpret_cast<uint64_t>(original.Get()) != orig) {
            ++mismatches;
            return;
        }
        c->VSGetConstantBuffers(slot,1,&old);
        if (old && SUCCEEDED(c->QueryInterface(IID_PPV_ARGS(&extended)))) {
            extended->VSGetConstantBuffers1(slot,1,old.ReleaseAndGetAddressOf(),&first,&count);
        }
        ctx = c;
        c->VSSetConstantBuffers(slot,1,&cb);
        boundOffsets=cb;
        c->VSSetShader(shader,nullptr,0);
        id = reinterpret_cast<uint64_t>(shader);
        ++bound;
        onBind();
    }
    ~Scope() {
        if (!ctx) return;
        ctx->VSSetShader(original.Get(),nullptr,0);
        if (extended) extended->VSSetConstantBuffers1(slot,1,old.GetAddressOf(),&first,&count);
        else ctx->VSSetConstantBuffers(slot,1,old.GetAddressOf());
    }
    uint64_t vsId() const noexcept { return id; }
    // Main-view replays must skip the reflected camera, even for an
    // unmodified VS sharing both OM targets with the main view.
    bool reflected() const noexcept { return mirrorView; }
    ID3D11Buffer* constants() const noexcept { return boundOffsets; }
    explicit operator bool() const noexcept { return ctx != nullptr; }
};

class Patcher {
    using Offset = std::shared_ptr<ComPtr<ID3D11Buffer>>;
    using Bytes = std::vector<unsigned char>;
    struct Entry {
        unsigned vs = 0, kind = 0;
        bool camera = false; // reads the view constants of b2
        std::shared_ptr<const Bytes> code;
        std::mutex mx;
        std::atomic_bool attempted{};
        ComPtr<ID3D11VertexShader> shader;
    };
    struct Frame {
        unsigned scene=0, depth=0;
        bool ok() const noexcept { return scene && depth; }
        void merge(const Frame& f) noexcept { scene+=f.scene; depth+=f.depth; }
    };
    struct View {
        unsigned w = 0, h = 0, pass = 0;
        bool checked = false;
        Frame recorded;
        ID3D11DeviceContext* immediate=nullptr;
        Offset cb;
    };
    using EntryPtr = std::shared_ptr<Entry>;
    using ViewPtr = std::shared_ptr<View>;
    mutable std::mutex mx;
    std::unordered_map<uint64_t,EntryPtr> shaders;
    std::unordered_map<const void*,ViewPtr> states;
    std::atomic_bool enabled{}, initialized{};
    ID3D11DeviceContext* nativeImmediate=nullptr;
    Frame executing, previous;
    unsigned long long validFrames=0, incompleteFrames=0;
    Offset offsets;
    unsigned width = 0, height = 0, displayW = 0, displayH = 0;
    std::atomic_uint created{}, errors{}, main{}, early{}, unexpected{}, reflected{}, mirrorDraws{}, viewport{}, mirrorPlanes{}, water{}, missed{};
    std::atomic_uint markCalls{}, padded{}, multi{}, noZ{}, fmtSkip{}, sizeSkip{}, sceneBinds{}, earlyBinds{};
    std::atomic_uint bindCalls{}, empty{}, fallback{}, recovered{}, noPass{}, unset{};

    // D3D11 serializes access to a single recording context, while TS4
    // records independent lists on several threads. Do not serialize these
    // draws on a global lock. Weak entries expire on reset, replacement,
    // resize or teardown without extending COM object lifetimes.
    ViewPtr currentView(const void* key) {
        struct Cached { const Patcher* owner{}; const void* key{}; std::weak_ptr<View> value; };
        static thread_local Cached cached;
        if (cached.owner==this && cached.key==key) {
            if (auto v=cached.value.lock()) return v;
        }
        std::lock_guard lock(mx);
        auto it=states.find(key);
        if (it==states.end()) return {};
        cached={this,key,it->second};
        return it->second;
    }

    EntryPtr currentShader(uint64_t id, unsigned vs) {
        struct Cached { const Patcher* owner{}; uint64_t id{}; std::weak_ptr<Entry> value; };
        static thread_local Cached cache[128];
        auto& tag=cache[vs&127u];
        if (tag.owner==this && tag.id==id) {
            if (auto e=tag.value.lock(); e && e->vs==vs) return e;
        }
        std::lock_guard lock(mx);
        auto it=shaders.find(id);
        if (it==shaders.end() || it->second->vs!=vs) return {};
        tag={this,id,it->second};
        return it->second;
    }

    static bool dimensions(ID3D11View* view, UINT& w, UINT& h, UINT& samples) {
        ComPtr<ID3D11Resource> res;
        ComPtr<ID3D11Texture2D> tex;
        view->GetResource(&res);
        if (!res || FAILED(res.As(&tex))) return false;
        D3D11_TEXTURE2D_DESC t{};
        tex->GetDesc(&t);
        if (t.ArraySize != 1 || t.MipLevels != 1) return false;
        w=t.Width; h=t.Height; samples=t.SampleDesc.Count;
        return samples > 0;
    }
    static bool colorFormat(DXGI_FORMAT f) noexcept {
        return f == DXGI_FORMAT_B8G8R8A8_UNORM || f == DXGI_FORMAT_R8G8B8A8_UNORM
            || f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    }
    static unsigned classify(UINT count, ID3D11RenderTargetView* color, ID3D11DepthStencilView* depth,
                             UINT& w, UINT& h) {
        if (!depth || count > 1) return 0;
        D3D11_DEPTH_STENCIL_VIEW_DESC z{};
        depth->GetDesc(&z);
        if (z.Format != DXGI_FORMAT_D24_UNORM_S8_UINT && z.Format != DXGI_FORMAT_D32_FLOAT) return 0;
        UINT samples=0;
        if (!dimensions(depth,w,h,samples)) return 0;
        if (!color) return z.Format == DXGI_FORMAT_D32_FLOAT && samples == 1 ? 2 : 0;
        D3D11_RENDER_TARGET_VIEW_DESC r{};
        color->GetDesc(&r);
        UINT x=0,y=0,s=0;
        if (!colorFormat(r.Format) || !dimensions(color,x,y,s) || x!=w || y!=h || samples!=s) return 0;
        return 1;
    }

    void mark(const void* key, UINT count, ID3D11RenderTargetView* color, ID3D11DepthStencilView* depth,
              bool native=false) {
        if (!native) ++markCalls;
        UINT w=0,h=0;
        const unsigned p = classify(count,color,depth,w,h);
        std::lock_guard lock(mx);
        auto& binding = states[key];
        if (!binding) binding=std::make_shared<View>();
        auto& v=*binding;
        v.immediate=nativeImmediate;
        if (v.cb!=offsets) v.cb=offsets;
        v.checked = native || !depth || count>1 || p!=0; // recover only a missed/unknown bind
        // PseudoResolutionRatio can use a smaller viewport in a permanent
        // full-size allocation. Match the exact active rect again at draw.
        // The TS4 shadow atlas is also D32 and must never qualify here.
        const bool sameAspect = height && h &&
            std::abs(double(width)-double(height)*double(w)/double(h)) <= 4.0;
        // In the Balanced capture the early depth pass stays at native
        // 2560x1440 even though the color world uses 1485x835. NDC jitter
        // is the same in both passes (pixel shifts scale with viewport).
        const bool fullEarly = p==2 && w==displayW && h==displayH;
        v.w=fullEarly ? displayW : width; v.h=fullEarly ? displayH : height;
        v.pass = p && width && height && w>=width && h>=height && sameAspect ? p : 0;
        // The first static capture may precede the first jittered frame.
        // The reflected world has to be known in warmup and in ray-only
        // diagnostics too.
        if (!enabled.load(std::memory_order_relaxed)) v.pass = p==1 ? 1u : 0u;
        if (native) {
            if (v.pass) ++recovered;
        } else if (count > 1) ++multi;
        else if (!depth) ++noZ;
        else if (!p) ++fmtSkip;
        else if (!v.pass) ++sizeSkip;
        else if (p==1) ++sceneBinds;
        else ++earlyBinds;
    }

    void recover(const void* key, ID3D11DeviceContext* c) {
        ++fallback;
        ID3D11RenderTargetView* rt[8]{};
        ComPtr<ID3D11DepthStencilView> z;
        c->OMGetRenderTargets(8,rt,&z);
        UINT active=8;
        while (active && !rt[active-1]) --active;
        mark(key,active,rt[0],z.Get(),true);
        for (auto* view : rt) if (view) view->Release();
    }

    Scope apply(const void* key, ID3D11DeviceContext* c, uint64_t vsId, unsigned vs, unsigned ps) {
        const bool shifting=enabled.load(std::memory_order_relaxed);
        closing=camera=false;
        ++bindCalls;
        if (!c) { ++unset; return Scope(vsId); }
        auto view=currentView(key);
        if (shifting && (!view || (!view->pass && !view->checked))) {
            if (!view) ++empty;
            if (role(vs)) {
                recover(key,c);
                view=currentView(key);
            }
        }
        if (!view || !view->pass) { ++noPass; return Scope(vsId); }
        const auto pass=view->pass,w=view->w,h=view->h;
        // The reflected world lands in the picture that DLAA accumulates. It needs
        // the same subpixel offset, or every frame repeats the same bare steps.
        // It stays marked, no other pass may take it for the main view.
        const auto part = pass==1 ? Mirror::read(c,vs,ps) : Mirror::World;
        const bool inside = part==Mirror::Reflected;
        closing = part==Mirror::Closing;
        if (inside && !mirrorShift.load(std::memory_order_relaxed)) { ++reflected; return Scope(vsId,true); }
        if (!shifting) return Scope(vsId,inside);
        if (!vsId || !vs) { ++unset; return Scope(vsId,inside); }
        auto e=currentShader(vsId,vs);
        if (!e) {
            if (role(vs)&pass) ++missed;
            return Scope(vsId,inside);
        }
        camera = inside && e->camera;
        if (!(pass&e->kind) || !view->cb) return Scope(vsId,inside);
        UINT count = 1;
        D3D11_VIEWPORT vp{};
        c->RSGetViewports(&count,&vp);
        if (count != 1 || vp.TopLeftX != 0 || vp.TopLeftY != 0 || vp.Width != float(w) || vp.Height != float(h)) {
            ++viewport;
            return Scope(vsId,inside);
        }
        if (!e->attempted.load(std::memory_order_acquire)) {
            std::shared_ptr<const Bytes> code;
            {
                std::lock_guard lock(e->mx);
                code=e->code;
            }
            if (code) {
                // Create and release outside both registries. A deferred
                // recorder may race us on first use; publish exactly once.
                ComPtr<ID3D11Device> d;
                ComPtr<ID3D11VertexShader> candidate;
                c->GetDevice(&d);
                if (d) d->CreateVertexShader(code->data(),code->size(),nullptr,&candidate);
                std::lock_guard lock(e->mx);
                if (e->code) {
                    if (candidate) {e->shader.Swap(candidate);++created;}
                    else ++errors;
                    e->code.reset();
                    e->attempted.store(true,std::memory_order_release);
                }
            }
        }
        if (!e->shader) return Scope(vsId,inside);
        if (e->kind & 4) ++mirrorPlanes;
        if (vs==0xb5d25a39u || vs==0x33a6e298u) ++water;
        return Scope(c,vsId,e->shader.Get(),view->cb->Get(),pass==1 ? main : early,unexpected,[&](){
            if (c==view->immediate) {
                std::lock_guard lock(mx);
                if (enabled) ++(pass==1 ? executing.scene : executing.depth);
            } else {
                auto& local=view->recorded;
                ++(pass==1 ? local.scene : local.depth);
            }
            if (inside) ++mirrorDraws;
        },inside);
    }
public:
    static constexpr unsigned slot = 13;
    std::atomic_bool mirrorShift{true};
    // The last bind on this thread was the quad that ends a reflected world.
    static inline thread_local bool closing=false;
    // It was a draw of the reflected world that reads its camera from b2.
    static inline thread_local bool camera=false;
    // Gather observes the draw before bind.
    bool reflecting(const void* key, ID3D11DeviceContext* c, unsigned vs, unsigned ps) {
        auto view=currentView(key);
        return view && view->pass==1 && c && Mirror::read(c,vs,ps)==Mirror::Reflected;
    }
    void init(uint64_t id,unsigned hash,const void* bytes,size_t size) {
        const unsigned which = role(hash);
        if (!which || !id || !bytes) return;
        auto e = std::make_shared<Entry>();
        auto code=std::make_shared<Bytes>();
        if (!patch(bytes,size,*code,slot,&e->camera)) { ++errors; return; }
        e->code=std::move(code);
        e->kind=which;
        e->vs=hash;
        EntryPtr retired;
        {
            std::lock_guard lock(mx);
            auto& old = shaders[id];
            retired = std::move(old);
            old = std::move(e);
        }
    }
    void erase(uint64_t id) {
        EntryPtr retired;
        std::lock_guard lock(mx);
        auto it=shaders.find(id);
        if (it != shaders.end()) {
            retired=std::move(it->second);
            shaders.erase(it);
        }
    }
    void reset(const void* key) {
        std::lock_guard lock(mx);
        states.erase(key);
    }
    // ReShade reports two distinct events. Closing a deferred list transfers
    // its recorded draws, while executing on the immediate submits the list.
    // A draw recorded ahead of the current frame cannot make it valid.
    void submit(const void* dest,const void* source,bool immediate) {
        if (!dest || !source || dest==source) return;
        std::lock_guard lock(mx);
        auto it=states.find(source);
        if (it==states.end()) {
            if (!immediate) states.erase(dest);
            return;
        }
        if (immediate) executing.merge(it->second->recorded);
        else {
            const auto frame=it->second->recorded;
            it->second->recorded={};
            auto& pending=states[dest];
            if (!pending) pending=std::make_shared<View>();
            pending->recorded=frame;
        }
    }
    bool stable() const {
        std::lock_guard lock(mx);
        return enabled && executing.ok();
    }
    void stop() {
        enabled=false;
        initialized=false;
        Offset retired;
        std::lock_guard lock(mx);
        width=height=displayW=displayH=0;
        nativeImmediate=nullptr;
        executing=previous={};
        validFrames=incompleteFrames=0;
        states.clear();
        retired=std::move(offsets);
    }
    void clear() {
        stop();
        decltype(shaders) retired;
        std::lock_guard lock(mx);
        retired.swap(shaders);
    }
    bool start(ID3D11DeviceContext* immediate) {
        stop();
        if (!immediate || immediate->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
        ComPtr<ID3D11Device> dev;
        immediate->GetDevice(&dev);
        D3D11_BUFFER_DESC b{}; b.ByteWidth=16; b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        const float zero[4]{};
        D3D11_SUBRESOURCE_DATA initData{zero,0,0};
        auto cb=std::make_shared<ComPtr<ID3D11Buffer>>();
        if (FAILED(dev->CreateBuffer(&b,&initData,cb->GetAddressOf()))) { ++errors; return false; }
        std::lock_guard lock(mx);
        offsets = std::move(cb);
        nativeImmediate=immediate;
        initialized=true;
        return true;
    }
    bool ready() const noexcept { return initialized.load(); }
    // True once a reflected world has been drawn with the offset.
    bool mirrors() const noexcept { return mirrorDraws.load()!=0; }
    bool active() const noexcept { return enabled.load(); }
    // Update on the immediate context before executing any participating
    // command lists. Recording may lead execution by one or more presents.
    bool phase(ID3D11DeviceContext* immediate, UINT inW, UINT inH, float dx, float dy, bool enable,
               UINT outW=0, UINT outH=0) {
        if (!ready() || !immediate || immediate->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
        const bool run = enable && inW && inH && inW<=16384 && inH<=16384
            && std::isfinite(dx) && std::isfinite(dy) && std::abs(dx)<=1 && std::abs(dy)<=1;
        if (!run && !enabled.load()) return false;
        Offset cb;
        {
            std::lock_guard lock(mx);
            if (!offsets) return false;
            cb=offsets;
            if (enabled) {
                previous=executing;
                ++(previous.ok() ? validFrames : incompleteFrames);
            }
            executing={};
            if (!run || inW!=width || inH!=height || outW!=displayW || outH!=displayH) states.clear();
            width=inW; height=inH;
            displayW=outW; displayH=outH;
            enabled=run;
        }
        const float offset[4]={run ? 2*dx/float(inW) : 0.f, run ? -2*dy/float(inH) : 0.f, 0, 0};
        immediate->UpdateSubresource(cb->Get(),0,nullptr,offset,0,0);
        return run;
    }
    void targets(reshade::api::command_list* c,uint32_t count,const reshade::api::resource_view* views,
                 reshade::api::resource_view dsv) {
        // D3D11 and ReShade can send eight slots with null trailing entries.
        // Count only the real occupied span. Holes stay holes and fail MRT.
        const auto supplied=count;
        if (!views) count=0;
        else if (count<=8) while (count && !views[count-1].handle) --count;
        if (count<supplied) ++padded;
        auto* color = count && views ? reinterpret_cast<ID3D11RenderTargetView*>(views[0].handle) : nullptr;
        mark(c,count,color,reinterpret_cast<ID3D11DepthStencilView*>(dsv.handle));
    }
    Scope bind(reshade::api::command_list* c,uint64_t vsId,unsigned vs,unsigned ps) {
        if (!enabled.load(std::memory_order_relaxed)) return Scope(vsId);
        return apply(c,reinterpret_cast<ID3D11DeviceContext*>(c->get_native()),vsId,vs,ps);
    }
    void report(FILE* f) {
        if (!f) return;
        std::lock_guard lock(mx);
        fprintf(f,"jitter ready=%d active=%d size=%ux%u display=%ux%u pool=%zu created=%u main=%u early=%u "
                  "water=%u mirror=%u reflectedDraws=%u reflectedSkip=%u viewportSkip=%u missing=%u mismatch=%u errors=%u\n",
                  int(ready()),int(active()),width,height,displayW,displayH,shaders.size(),created.load(),main.load(),early.load(),
                  water.load(),mirrorPlanes.load(),mirrorDraws.load(),reflected.load(),viewport.load(),missed.load(),unexpected.load(),errors.load());
        fprintf(f,"jitterTargets marks=%u padded=%u mrt=%u noZ=%u format=%u size=%u scene=%u early=%u "
                  "binds=%u noVS=%u empty=%u nativeCheck=%u recovered=%u noPass=%u\n",
                  markCalls.load(),padded.load(),multi.load(),noZ.load(),fmtSkip.load(),sizeSkip.load(),sceneBinds.load(),
                  earlyBinds.load(),bindCalls.load(),unset.load(),empty.load(),fallback.load(),recovered.load(),noPass.load());
        fprintf(f,"jitterCoverage lastScene=%u lastEarly=%u valid=%llu incomplete=%llu\n",
                previous.scene,previous.depth,validFrames,incompleteFrames);
    }
};
} // namespace ts4jitter
