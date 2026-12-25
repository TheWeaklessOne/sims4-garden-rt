#pragma once
#include "native.h"
#include <memory>
#include <type_traits>
namespace ts4probe::impl {
class Capture {
    // The guard protects CPU metadata only. Hold a shared owner across native
    // calls without copying a ComPtr (even AddRef/Release may enter the driver).
    // Only the immediate Present owner accesses the readback FIFO and scene.
    struct Slot : List { u64 ticket=0; };
    using Records=std::map<Key,Slot>;
    using Retired=Records::node_type;
    struct Session {
        Key immediate=0;
        ComPtr<Context> context;
        ComPtr<ID3D11Device> device;
        unsigned width=0,height=0;
        bool presenting=false;
        std::atomic<bool> retired=false;
        Records records;
        std::vector<List> executed;
        std::deque<Frame> reading;
    };
    static_assert(std::is_nothrow_move_constructible_v<Event> && std::is_nothrow_move_constructible_v<List>);
    std::mutex guard;
    std::atomic<bool> alive=false,hasRecords=false;
    u64 generation=0,serial=0,last=0;
    Light current{};
    std::shared_ptr<Session> session;
    static constexpr unsigned maxEvents=4096, maxLists=96;
    static constexpr u64 timeout=40;
    // Node owners live in the caller, outside the lock. A full execution
    // queue, a reset or a replacement must not release staging buffers here.
    static void append(Session& s,Retired& node) {
        if(node && s.executed.size()<maxLists)
            s.executed.push_back(std::move(node.mapped()));
    }
    static void flushImmediate(Session& s,Retired& retired) {
        retired=s.records.extract(s.immediate);
        append(s,retired);
    }
    u64 retire() {
        std::shared_ptr<Session> old;
        std::lock_guard lock(guard);
        old=std::move(session);
        if(old) old->retired=true;
        alive=false;hasRecords=false;
        current={};last=0;
        return ++generation;
    }
    Slot* findSlot(const Session* owner,Key cmd,u64 ticket) {
        if(session.get()!=owner) return nullptr;
        auto& records=session->records;
        auto it=records.find(cmd);
        return it!=records.end() && it->second.ticket==ticket ? &it->second : nullptr;
    }
    void drain(Session& s,u64 f) {
        while (!s.reading.empty() && !s.retired) {
            auto& first=s.reading.front();
            const bool ready=first.collect(s.context.Get());
            if (!ready && f-first.stamp<=timeout) break;
            if(ready) {
                auto l=first.best();
                std::lock_guard lock(guard);
                if(session.get()!=&s) return;
                if(l.frame>=current.frame && (l.valid || l.ps)) current=l;
            }
            s.reading.pop_front();
        }
    }
public:
    bool interested(u64 f) const noexcept {
        if (!alive.load(std::memory_order_relaxed)) return false;
        // Skip hash lookup and the second lock on seven out of eight frames.
        // The sun changes slowly in real time.
        return f%8==0;
    }
    bool active() const noexcept { return alive.load(std::memory_order_relaxed); }
    void shutdown() {retire();}
    void startup(Key key, Context* c, unsigned w,unsigned h) {
        const auto epoch=retire();
        if (!key || !c || !w || !h || c->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
        auto next=std::make_shared<Session>();
        next->immediate=key; next->context=c; c->GetDevice(&next->device);
        if(!next->device) return;
        next->width=w; next->height=h;
        std::lock_guard lock(guard);
        if(epoch!=generation) return;
        session=std::move(next);
        alive=true;
    }
    Light latest() {
        std::lock_guard lock(guard);
        Light r=current;
        if (!session || last-r.frame>24) r.valid=false;
        return r;
    }
    void record(Key cmd,Context* c,u64 f,unsigned ps) {
        if(!c || !interested(f) || !receiver(ps)) return;
        std::shared_ptr<Session> owner;
        u64 ticket;
        {
            std::lock_guard lock(guard);
            if(!session) return;
            auto& records=session->records;
            if(records.size()>=maxLists && !records.count(cmd)) return;
            const bool first=records.empty();
            auto& list=records[cmd];
            if(first) hasRecords.store(true,std::memory_order_release);
            if(list.sampled) return;
            if(terrain(ps) && (list.sampledTerrain ||
               (current.valid && !terrain(current.ps) && f<=current.frame+12))) return;
            if(list.events.size()>=maxEvents) return;
            // One D3D recording thread per context. Reset, Finish, or key
            // reuse while outside the guard must invalidate the late sample.
            ticket=list.ticket=++serial;
            owner=session;
        }
        Event e;
        e.ps=ps;
        e.targets(c,owner->width,owner->height);
        if(owner->retired || !e.main) return;
        {
            // Skip the native copy when a reset already won during target inspection.
            std::lock_guard lock(guard);
            if(!findSlot(owner.get(),cmd,ticket)) return;
        }
        if(owner->retired) return;
        e.constants(c,owner->device.Get());
        if(!e.cb[Event::PS7].staging) return;
        std::lock_guard lock(guard);
        auto* p=findSlot(owner.get(),cmd,ticket);
        if(!p) return;
        if(terrain(ps)) p->sampledTerrain=true;
        else p->sampled=true;
        p->events.push_back(std::move(e));
    }
    void reset(Key k) {
        if(!hasRecords.load(std::memory_order_acquire)) return;
        Retired removed;
        std::lock_guard lock(guard);
        if(!session) return;
        auto& records=session->records;
        removed=records.extract(k);
        if(records.empty()) hasRecords.store(false,std::memory_order_release);
    }
    void transfer(Key dst,Key src) {
        if(dst==src || !hasRecords.load(std::memory_order_acquire)) return;
        Retired source,removed;
        std::lock_guard lock(guard);
        if(!session) return;
        auto& s=*session;
        auto& records=s.records;
        auto it=records.find(src);
        if(it==records.end()) return;
        source=records.extract(it);
        source.mapped().ticket=0;
        if(dst==s.immediate) {
            flushImmediate(s,removed);
            append(s,source);
        } else {
            removed=records.extract(dst);
            source.key()=dst;
            records.insert(std::move(source));
        }
        hasRecords.store(!records.empty(),std::memory_order_release);
    }
    void present(u64 f) {
        if(!active()) return;
        std::shared_ptr<Session> owner;
        Retired removed;
        Frame frame{};
        {
            std::lock_guard lock(guard);
            if(!session || session->presenting) return;
            owner=session;
            auto& s=*owner;
            last=f;
            flushImmediate(s,removed);
            hasRecords.store(!s.records.empty(),std::memory_order_release);
            frame.lists.swap(s.executed);
            s.presenting=true;
        }
        auto& s=*owner;
        struct Finish {
            std::mutex& guard;
            Session& s;
            ~Finish() {std::lock_guard lock(guard);s.presenting=false;}
        } finish{guard,s};
        // FIFO ownership lasts through the query and all nonblocking reads.
        // Concurrent Execute callbacks now populate only the following frame.
        drain(s,f);
        if(s.retired) return;
        if (!frame.lists.empty() && s.reading.size()<6) {
            frame.stamp=f;
            D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
            if(SUCCEEDED(s.device->CreateQuery(&q,&frame.ready)) && !s.retired) s.context->End(frame.ready.Get());
            s.reading.push_back(std::move(frame));
        }
    }
};
}
