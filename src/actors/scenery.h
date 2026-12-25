#pragma once
// Buildings, street furniture and object permutations selected by the packs.
// A nonzero variant has a geometry shader which keeps only
// the triangles near the camera and writes SV_Position alone.
#include <algorithm>
#include <iterator>
#include <utility>
#include <vector>
namespace ts4scenery { struct Shell {unsigned hash;unsigned short begin,end;unsigned char code;}; }
#include "scenery_table.h"
namespace ts4scenery {
inline const Vertex* find(unsigned vs,unsigned ps) noexcept {
    const auto* v=std::lower_bound(std::begin(vertices),std::end(vertices),vs,
        [](const Vertex& a,unsigned key){return a.hash<key;});
    if(v==std::end(vertices)||v->hash!=vs)return nullptr;
    // ps==0 is the vertex shader registration, before any draw is known.
    return !ps||std::binary_search(pixels+v->begin,pixels+v->end,ps)?v:nullptr;
}
// Walls and floors of every finish. Returns null for the pairs which
// gather/scene.h and layers/weather.h already list.
inline const Shell* shell(unsigned vs,unsigned ps) noexcept {
    const auto* v=std::lower_bound(std::begin(shells),std::end(shells),vs,
        [](const Shell& a,unsigned key){return a.hash<key;});
    if(v==std::end(shells)||v->hash!=vs)return nullptr;
    return !ps||std::binary_search(shellPixels+v->begin,shellPixels+v->end,ps)?v:nullptr;
}
// Floor plates of modular pieces, plate edges and floors without the eye
// vector. No other technique shares these pairs. Lamps shine through them as
// through every floor, their light already ends at the storey.
inline bool slab(unsigned vs,unsigned ps) noexcept {
    return std::binary_search(std::begin(slabs),std::end(slabs),(static_cast<unsigned long long>(vs)<<32)|ps);
}
inline unsigned variant(unsigned vs,unsigned ps) noexcept {
    const auto* v=ps?find(vs,ps):nullptr;
    return v?v->variant:0;
}
// The program adds light of its own, such as neon, a lamp shade or a window
// with a lit room. Unlike an animated screen its color may be remembered.
inline bool selfLit(unsigned ps) noexcept {
    return std::binary_search(std::begin(lights),std::end(lights),ps);
}
inline void note(std::vector<std::pair<unsigned,unsigned>>& ranges,std::size_t first,std::size_t end) {
    if(first>=end)return;
    if(!ranges.empty()&&std::size_t(ranges.back().first)+ranges.back().second==first)
        ranges.back().second+=unsigned(end-first);
    else ranges.emplace_back(unsigned(first),unsigned(end-first));
}
} // namespace ts4scenery
