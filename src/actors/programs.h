#pragma once
// The pair table is generated from named main techniques in the installed
// DX11 archive. A vertex shader can serve both SimSkin and SimGlass.
#include <algorithm>
#include <cstdint>
#include <iterator>

namespace ts4actors {
namespace detail {
struct Vertex {
    uint32_t hash;
    uint16_t begin,split,end; // sorted PS lists, split before TEXCOORD1.z tests
    uint8_t eye,layout;      // motion layout: 1=POSITION1 at v7, 2=at v8
    bool height,pose;        // TEXCOORD1.w test, proof from 188 VS rows
};
#include "pairs.inl"
inline const Vertex* find(unsigned vs) noexcept {
    auto it=std::lower_bound(std::begin(vertices),std::end(vertices),vs,
        [](const Vertex& v,unsigned key){return v.hash<key;});
    return it!=std::end(vertices)&&it->hash==vs ? it : nullptr;
}
} // namespace detail
struct Program { int eye=-1; unsigned cut=0,layout=0; bool proof=false; };
inline Program program(unsigned vs,unsigned ps) noexcept {
    const auto* v=detail::find(vs);
    if(!v)return {};
    if(!ps)return {v->eye}; // VS creation only, never admission to replay
    const auto* p=detail::pixels;
    unsigned cut=v->height?2u:0u;
    if(!std::binary_search(p+v->begin,p+v->split,ps)){
        if(!std::binary_search(p+v->split,p+v->end,ps))return {};
        cut|=1u;
    }
    return {v->eye,cut,v->layout,v->pose};
}
inline unsigned clip(unsigned vs,unsigned ps) noexcept {return program(vs,ps).cut;}
inline bool motionSkin(unsigned vs,unsigned ps) noexcept {
    const auto p=program(vs,ps);
    return p.layout!=0&&!p.cut;
}
inline bool tangentSkin(unsigned vs) noexcept {
    const auto* v=detail::find(vs);
    return v&&v->layout==2;
}
} // namespace ts4actors
