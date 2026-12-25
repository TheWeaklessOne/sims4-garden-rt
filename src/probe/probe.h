#pragma once
// Direction and colour of the sun or moon, read from the draws of the game.
// Include after frame/guide.h.
#include "capture.h"
namespace ts4probe {
using Command=reshade::api::command_list;
inline impl::Capture source;
inline uintptr_t id(Command* c) { return reinterpret_cast<uintptr_t>(c); }
struct Internal {
    bool previous=guide::inside;
    Internal(){guide::inside=true;}
    ~Internal(){guide::inside=previous;}
};
inline void start(Command* immediate) {
    Internal scope;
    source.startup(id(immediate),immediate?reinterpret_cast<ID3D11DeviceContext*>(immediate->get_native()):nullptr,
                   guide::width.load(),guide::height.load());
}
inline void stop(){ Internal scope;source.shutdown(); }
inline void reset(Command* c){if (!guide::inside) source.reset(id(c));}
inline void draw(Command* c,uint64_t frame) {
    if (guide::inside || !source.interested(frame)) return;
    unsigned ps=0;
    {
        std::lock_guard lock(guide::mx);
        auto it=guide::ctxs.find(c);
        if(it!=guide::ctxs.end()) ps=it->second.ps;
    }
    Internal scope;
    source.record(id(c),reinterpret_cast<ID3D11DeviceContext*>(c->get_native()),frame,ps);
}
inline void submit(Command* c,Command* second,uint64_t) {
    if(!guide::inside) source.transfer(id(c),id(second));
}
inline void present(uint64_t f) {
    if (guide::inside) return;
    Internal scope;
    source.present(f);
}
inline Light latest() { return source.latest(); }
}
