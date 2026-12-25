#pragma once
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace ts4lamps {
using U32=std::uint32_t;
inline constexpr U32 Capacity=32, GridWidth=16, GridHeight=15;

// Matches LampEmitter and LampParameters (b1) exactly. No pointers or handles
// in the upload. A zero-initialized packet makes the shader a no-op.
struct alignas(16) Emitter {
    float x,y,z,reach;                // world position and outer falloff
    float r,g,b,inner;                // color * actual dimmer * power, inner falloff
    float dx,dy,dz,cosOuter;          // surface->source cone axis, -2 for a point
    float bottom,top,stop,cosInner;   // floor bounds and finite source cutoff
    U32 rooms[8];                     // 16 x 16 mask, 0.75 game units per texel
};

// A burning candle or fireplace has a row of its own besides the row of its
// lamp. The script knows it by the tag and the state of the object, the colour
// has no say in it. inner is -1 there and the mask is empty, so every reader
// that does not know these rows drops them. The row carries the light of the
// flame at any time of the day.
//   dx  1 = fireplace or bonfire, 0 = candle
//   dz  1 = the clock of the game stands still
inline bool burns(const Emitter& e) noexcept {
    return e.inner==-1.f && e.cosOuter==1.f && (e.dx==0.f||e.dx==1.f) && (e.dz==0.f||e.dz==1.f) &&
           e.x>-32768.f && e.x<32768.f && e.y>-32768.f && e.y<32768.f && e.z>-32768.f && e.z<32768.f &&
           e.reach>=.5f && e.reach<=12.f && e.r>=0 && e.r<=4 && e.g>=0 && e.g<=4 && e.b>=0 && e.b<=4 && e.r+e.g+e.b>.001f;
}

struct alignas(16) Packet {
    U32 count;
    float strength,night;
    U32 generation;
    float originX,originZ,invStep;
    U32 windows;                      // how many of the emitters are windows, 0 = the shader has no work with them
    float lowerX,lowerY,lowerZ,pad0;
    float upperX,upperY,upperZ,pad1;
    U32 grid[GridHeight][GridWidth]; // bit i if emitter i can reach the cell
    Emitter emitters[Capacity];
};
static_assert(sizeof(Emitter)==96 && offsetof(Emitter,rooms)==64);
static_assert(offsetof(Packet,grid)==64 && offsetof(Packet,emitters)==1024);
static_assert(sizeof(Packet)==4096 && std::is_trivially_copyable_v<Packet>);

// A window in an outer wall lets the light of the sky in, the game adds it to
// the same light maps without any occlusion. Its row is unknown to readers
// that have no use for it: inner is -2 minus the inner radius there.
//   d      towards the outside, level with the ground
//   stop   half the height, cosInner half the width in metres
// The shader gets cosOuter -3 instead, with the true inner radius.
inline bool pane(const Emitter& e) noexcept {
    const float axis=e.dx*e.dx+e.dy*e.dy+e.dz*e.dz;U32 room=0;for (U32 mask:e.rooms) room|=mask;
    return room && e.inner<=-2.f && -e.inner-2.f<e.reach && e.cosOuter==1.f && axis>.98f && axis<1.02f &&
           e.x>-32768.f && e.x<32768.f && e.y>-32768.f && e.y<32768.f && e.z>-32768.f && e.z<32768.f &&
           e.reach>=.5f && e.reach<=12.f && e.r>=0 && e.r<=4 && e.g>=0 && e.g<=4 && e.b>=0 && e.b<=4 && e.r+e.g+e.b>.001f &&
           e.top-e.bottom>=.1f && e.top-e.bottom<=8.f && e.stop>=.05f && e.stop<=8.f && e.cosInner>=.05f && e.cosInner<=8.f;
}
} // namespace ts4lamps
