#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>
#include "../frame/dxbc_container.h"

// What a pool shows below its surface comes from a copy of the screen. The game
// makes that copy 1024x512, and tile seams and submerged edges turn into steps
// of 2.5 pixels. Here the same moment of the screen is also kept at full size,
// and the pool reads that one.
//
// The full copy carries the subpixel offset of the frame, while the coordinates
// of the pool do not. The shader of the pool gets one instruction that adds it.
namespace ts4map {
using Microsoft::WRL::ComPtr;

constexpr unsigned poolPS=0x4b75227cu; // t1 is the copied screen, t5 the reflection

// ps_5_0. One mad in front of the only sample of t1, nothing else is touched.
inline bool shiftRefraction(const void* bytes,size_t size,std::vector<unsigned char>& output,unsigned cb=13) {
    namespace dx=ts4skin::detail;
    using U=uint32_t;
    dx::Container box;
    if (!bytes || size<40 || size>(1u<<20) || !dx::parse(bytes,size,box)) return false;
    auto* blob=dx::find(box,dx::fourcc("SHEX"));
    if (!blob || blob->data.size()%4 || blob->data.size()<12) return false;
    std::vector<U> code(blob->data.size()/4);
    std::memcpy(code.data(),blob->data.data(),blob->data.size());
    if (code[0]!=0x50 || code[1]!=code.size()) return false;
    U declare=0,at=0,coordinate=0,found=0;
    for (U i=2;i<code.size();) {
        const U op=code[i]&0x7ffu;
        const U n=op==53?(i+1<code.size()?code[i+1]:0):(code[i]>>24)&127u;
        if (!n || i+n>code.size()) return false;
        if (op==89) {
            if (n!=4 || code[i+2]==cb) return false;
            if (!declare) declare=i;
        }
        if (op==69) { // sample
            U k=i;
            while (k<i+n && (code[k]>>31)) ++k; // extended opcode tokens
            ++k;
            // dst rN, coordinate rM.xyxx, resource tK, sampler sL
            if (k+8!=i+n) return false;
            if (code[k+5]==1) {
                if (code[k+2]!=0x00100046u) return false;
                at=i;coordinate=code[k+3];++found;
            }
        }
        i+=n;
    }
    if (found!=1 || !declare) return false;
    // mad rM.xy, cb[0].xyxx, l(.5,-.5,0,0), rM.xyxx turns an offset in clip space into one in the picture
    code.insert(code.begin()+at,{0x0d000032u,0x00100032u,coordinate,0x00208046u,cb,0u,
                                 0x00004002u,0x3f000000u,0xbf000000u,0u,0u,0x00100046u,coordinate});
    code.insert(code.begin()+declare,{0x04000059u,0x00208e46u,cb,1u});
    code[1]=U(code.size());
    blob->data.resize(code.size()*4);
    std::memcpy(blob->data.data(),code.data(),blob->data.size());
    output=dx::build(box);
    return true;
}

class Below {
    struct Shape {
        UINT w=0,h=0;
        DXGI_FORMAT storage=DXGI_FORMAT_UNKNOWN,format=DXGI_FORMAT_UNKNOWN;
        bool operator==(const Shape&) const=default;
    };
    struct Full {
        Shape shape;
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        ComPtr<ID3D11PixelShader> shader; // may be missing, then the copy is read without the offset
    };
    using FullPtr=std::shared_ptr<Full>;
    struct List {
        bool bound=false; // the small copy is the current target
        unsigned copies=0;
        FullPtr fresh;    // our copy shows the same moment as the small one
    };
    std::mutex mx; // no D3D11 call is made under it
    std::unordered_map<const void*,std::shared_ptr<List>> lists;
    std::shared_ptr<const std::vector<unsigned char>> code;
    Shape wanted,failed;
    std::atomic<FullPtr> current;
    // Compared only, never dereferenced. The game puts copies of the reflection
    // into the same small target, so the picture they are taken from matters too.
    std::atomic<const void*> shrunk{},screen{};
    std::atomic_uint needed{1};
    std::atomic_bool enabled{};
    std::atomic<uint64_t> frame{},used{};
    std::atomic_uint copies{},draws{},missed{},errors{};

    static ComPtr<ID3D11Texture2D> texture(ID3D11View* view) {
        ComPtr<ID3D11Resource> r;ComPtr<ID3D11Texture2D> t;
        if (view) { view->GetResource(&r);r.As(&t); }
        return t;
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
    void copy(ID3D11DeviceContext* c,List& l) {
        l.fresh.reset();
        ComPtr<ID3D11ShaderResourceView> view;
        c->PSGetShaderResources(0,1,&view);
        auto from=texture(view.Get());
        if (!from || static_cast<ID3D11Resource*>(from.Get())!=screen.load()) return;
        if (++l.copies>needed.load()) return; // later copies feed other effects
        D3D11_TEXTURE2D_DESC t{};from->GetDesc(&t);
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};view->GetDesc(&v);
        if (t.ArraySize!=1 || t.MipLevels!=1 || t.SampleDesc.Count!=1) return;
        const Shape shape{t.Width,t.Height,t.Format,v.Format};
        auto full=current.load();
        if (full && full->shape==shape) {
            c->CopyResource(full->texture.Get(),from.Get());
            l.fresh=std::move(full);++copies;
        } else { std::lock_guard lock(mx);wanted=shape; }
    }
public:
    // Holds our copy, the shader and the offset for one draw of the pool.
    class Scope {
        ID3D11DeviceContext* c=nullptr;
        ComPtr<ID3D11ShaderResourceView> view;
        ComPtr<ID3D11PixelShader> shader;
        bool offset=false;
        friend class Below;
    public:
        Scope()=default;
        Scope(const Scope&)=delete;
        Scope& operator=(const Scope&)=delete;
        ~Scope() {
            if (!c) return;
            c->PSSetShaderResources(1,1,view.GetAddressOf());
            if (offset) {
                ID3D11Buffer* none=nullptr;
                c->PSSetShader(shader.Get(),nullptr,0);
                c->PSSetConstantBuffers(13,1,&none);
            }
        }
        explicit operator bool() const noexcept { return c!=nullptr; }
    };
    void init(unsigned hash,const void* bytes,size_t size) {
        if (hash!=poolPS) return;
        auto out=std::make_shared<std::vector<unsigned char>>();
        if (!shiftRefraction(bytes,size,*out)) { ++errors;return; }
        std::lock_guard lock(mx);
        code=std::move(out);
    }
    void targets(const void* key,ID3D11RenderTargetView* color) {
        auto* id=shrunk.load(std::memory_order_acquire);
        if (!id || !enabled) return;
        const bool ours=color && identity(color)==id;
        auto l=list(key,ours);
        if (!l) return;
        l->bound=ours;
        if (ours) l->fresh.reset();
    }
    void draw(const void* key,ID3D11DeviceContext* c,unsigned ps) {
        if (ps!=0xe654386fu || !enabled || !shrunk.load(std::memory_order_acquire)) return;
        if (auto l=list(key,false);l && l->bound) copy(c,*l);
    }
    // Around the draw of the pool. offsets is what moved its vertices, or null.
    void bind(const void* key,ID3D11DeviceContext* c,unsigned ps,ID3D11Buffer* offsets,Scope& s) {
        if (ps!=poolPS || !enabled) return;
        ComPtr<ID3D11ShaderResourceView> view;
        c->PSGetShaderResources(1,1,&view);
        if (!view) return;
        used=frame.load();
        ComPtr<ID3D11RenderTargetView> target;
        c->OMGetRenderTargets(1,&target,nullptr);
        screen=identity(target.Get());
        const void* id=identity(view.Get());
        if (id!=shrunk.load()) { shrunk.store(id,std::memory_order_release);needed=1;++missed;return; }
        auto l=list(key,false);
        if (!l || !l->fresh) {
            if (l && l->copies>needed.load() && l->copies<=4) needed=l->copies;
            ++missed;return;
        }
        auto* ours=l->fresh->view.Get();
        s.c=c;s.view=std::move(view);
        c->PSSetShaderResources(1,1,&ours);
        ++draws;
        if (!offsets || !l->fresh->shader) return;
        ComPtr<ID3D11Buffer> old;UINT classes=0;
        c->PSGetConstantBuffers(13,1,&old);
        c->PSGetShader(&s.shader,nullptr,&classes);
        if (old || classes || !s.shader) { s.shader.Reset();return; }
        s.offset=true;
        c->PSSetConstantBuffers(13,1,&offsets);
        c->PSSetShader(l->fresh->shader.Get(),nullptr,0);
    }
    void reset(const void* key) {
        std::shared_ptr<List> old;
        std::lock_guard lock(mx);
        auto it=lists.find(key);
        if (it!=lists.end()) { old=std::move(it->second);lists.erase(it); }
    }
    void present(ID3D11DeviceContext* c,uint64_t f,bool on) {
        frame=f;enabled=on;
        if (!on || (shrunk.load() && f>used.load()+600)) {
            if (shrunk.exchange(nullptr)) {
                current.store({});
                std::lock_guard lock(mx);
                wanted=failed={};
            }
            return;
        }
        Shape next;std::shared_ptr<const std::vector<unsigned char>> bytes;
        {
            std::lock_guard lock(mx);
            next=std::exchange(wanted,{});bytes=code;
            if (!next.w || next==failed) return;
        }
        auto full=std::make_shared<Full>();
        full->shape=next;
        ComPtr<ID3D11Device> d;c->GetDevice(&d);
        D3D11_TEXTURE2D_DESC t{};
        t.Width=next.w;t.Height=next.h;t.MipLevels=t.ArraySize=1;t.Format=next.storage;t.SampleDesc.Count=1;
        t.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format=next.format;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;
        if (FAILED(d->CreateTexture2D(&t,nullptr,&full->texture)) ||
            FAILED(d->CreateShaderResourceView(full->texture.Get(),&v,&full->view))) {
            ++errors;
            std::lock_guard lock(mx);
            failed=next;
            return;
        }
        if (!bytes || FAILED(d->CreatePixelShader(bytes->data(),bytes->size(),nullptr,&full->shader))) ++errors;
        current.store(std::move(full));
    }
    // Draws of the pool that had to take the copy of the game.
    unsigned game() const noexcept { return missed.load(); }
    void clear() {
        enabled=false;shrunk=nullptr;current.store({});
        decltype(lists) old;
        std::lock_guard lock(mx);
        old.swap(lists);wanted=failed={};
    }
    void report(FILE* f) {
        auto full=current.load();
        std::fprintf(f,"poolBelow enabled=%d copy=%ux%u shifted=%d copies=%u draws=%u game=%u needed=%u errors=%u\n",
            int(enabled.load()),full?full->shape.w:0,full?full->shape.h:0,int(full&&full->shader),
            copies.load(),draws.load(),missed.load(),needed.load(),errors.load());
    }
};
} // namespace ts4map
