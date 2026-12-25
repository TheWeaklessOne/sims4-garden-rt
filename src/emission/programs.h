#pragma once
#include <array>
#include <cstddef>
// Only exact main-view pairs. A VS-only query identifies bytecode at
// creation; gather::classify handles the invalid null PS separately.
namespace ts4emit {
inline constexpr bool enabled = true;
inline constexpr bool cutout(unsigned vs,unsigned ps) noexcept {
    return enabled && vs==0x1dcd86c8u && (!ps || ps==0xcd229c8au);
}
// Active, depth-writing VideoSurface. Inactive screens use a lit, reflective
// material and remain ordinary geometry. Never infer emission from a VS alone.
struct Video { unsigned vs, ps, maps, rows; };
inline constexpr Video videos[] = {
    {0x91b3081a,0xc6029b77,1,1},  {0x8ef7e727,0xfd9777e5,1,1},
    {0x0e055071,0x1a3dc14c,1,1},  {0x7f1cd53d,0x1a3dc14c,1,1},
    {0x08861042,0x76b733a2,1,1},  {0x91b3081a,0xc5984937,2,11},
    {0x8ef7e727,0xdecb3eca,2,11}, {0x0e055071,0x0dc37697,2,11},
    {0x7f1cd53d,0x0dc37697,2,11}, {0x08861042,0x7ef880ae,2,11},
    {0x4b75c7d9,0xab66ac6b,2,10}, {0xd31bca10,0xf49e3c18,2,10},
    {0x91941ff2,0x7c66c30c,2,10}, {0x4203d5f8,0x7c66c30c,2,10},
    {0x70b956ee,0xb9e57f16,2,10}, {0x4b75c7d9,0xcc63b46c,3,11},
    {0xd31bca10,0x654e6331,3,11}, {0x91941ff2,0x0a729ea8,3,11},
    {0x4203d5f8,0x0a729ea8,3,11}, {0x70b956ee,0x4b2c9a5d,3,11},
    {0xdc3dbbf2,0x4fcf1cce,1,1},  {0x116e195b,0x243dec10,1,1},
    {0xb2bb5ba4,0x1205491d,2,1},  {0x4069c021,0xefe1d69a,2,1},
};
// classify() runs on every draw. Reject unrelated bytecodes with a cheap
// lookup first, then always compare both full hashes for a positive match.
inline constexpr auto candidates=[] {
    std::array<unsigned char,256> flags{};
    for (auto v: videos) {
        flags[v.vs&255u]|=1u;
        flags[v.ps&255u]|=2u;
    }
    return flags;
}();
inline constexpr unsigned videoMaps(unsigned ps) noexcept {
    if (!enabled || !(candidates[ps&255u]&2u)) return 0;
    for (auto v: videos) if (v.ps==ps) return v.maps;
    return 0;
}
inline constexpr unsigned videoRows(unsigned ps) noexcept {
    if (!enabled || !(candidates[ps&255u]&2u)) return 0;
    for (auto v: videos) if (v.ps==ps) return v.rows;
    return 0;
}
inline constexpr bool screen(unsigned vs,unsigned ps) noexcept {
    if (!enabled) return false;
    if (vs==0xabe8eaf1u) return !ps || ps==0x689b5163u;
    if (!(candidates[vs&255u]&1u)) return false;
    for (auto v: videos) if (v.vs==vs && (!ps || v.ps==ps)) return true;
    return false;
}
// A geometry tag blocks persistence of animated texels, not a light source.
// Only the freshly replayed pixel shader can prove current emission.
template<class Snapshot>
inline void note(Snapshot& s,std::size_t firstTriangle) {
    if (!enabled) return;
    const auto end=s.statics.size()/9;
    if (firstTriangle<end)
        s.emissive.emplace_back(static_cast<unsigned>(firstTriangle),
                                static_cast<unsigned>(end-firstTriangle));
}
}
