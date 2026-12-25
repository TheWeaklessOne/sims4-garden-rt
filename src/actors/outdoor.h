#pragma once
#include <iterator>
#include "outdoor_table.h"
// Shaders_DX11.precomp, Steam build 27402457. The outdoor signature is
// independent of the shading permutation. With packs installed the game
// draws overlay and control-map permutations in every world. Keep the
// actual VS and PS on every SO record and only use the dry hashes for
// geometry comparisons.
namespace ts4outdoor {
struct Pair {
    unsigned vs{},ps{}; // dry geometry equivalent
    int tex=-1;         // eye - world, or -1 to recover from clip XYW
    bool isRoad=false;
};
inline constexpr const Row* find(unsigned vs,unsigned ps){
    unsigned lo=0,hi=unsigned(std::size(rows));
    while(lo<hi){
        const unsigned mid=(lo+hi)/2;
        if(rows[mid].vs<vs||(rows[mid].vs==vs&&rows[mid].ps<ps))lo=mid+1;else hi=mid;
    }
    // ps==0 asks for the vertex shader alone, before any draw is known.
    return lo<std::size(rows)&&rows[lo].vs==vs&&(!ps||rows[lo].ps==ps)?rows+lo:nullptr;
}
inline constexpr Pair geometry(unsigned vs,unsigned ps){
    // Both terrain families export world - eye (opposite of Road).
    // Do not feed the signed TEXCOORD4/5 distances into the eye witness.
    if(vs==0xf991e356&&ps==0x58a2e677)return {vs,ps};
    const auto* row=find(vs,ps);
    return row?Pair{row->dryVs,row->dryPs,row->tex,row->isRoad}:Pair{};
}
inline constexpr bool ground(unsigned vs,unsigned ps){const auto q=geometry(vs,ps);return q.vs&&!q.isRoad;}
inline constexpr bool road(unsigned vs,unsigned ps){return geometry(vs,ps).isRoad;}
// Independent of the canonical draw identity. Snow changes foliage even
// at an unchanged camera position. Do not infer the weather from a floor.
inline constexpr unsigned surfaceMode(unsigned vs,unsigned ps){
    const auto* row=ps?find(vs,ps):nullptr;
    return row?row->weather:0;
}
inline constexpr unsigned cleanVertex(unsigned vs,unsigned ps){const auto q=geometry(vs,ps);return q.vs&&ps?q.vs:vs;}
inline constexpr unsigned cleanPixel(unsigned vs,unsigned ps){const auto q=geometry(vs,ps);return q.vs&&ps?q.ps:ps;}
// Additional 1..3-layer patches get a separate staging budget. They cannot
// displace the lot, room geometry, actors or the original 4-layer terrain.
inline constexpr bool detailTerrain(unsigned vs,unsigned ps){
    const auto q=geometry(vs,ps);
    return ps&&q.vs==0x861a4265&&q.ps!=0xe0f59ec3;
}
} // namespace ts4outdoor
