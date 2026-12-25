#pragma once
// Only complete VS/PS pairs in the installed DX11 archive. The replay verifies
// every variant's register packing against the actual VS signature.
namespace ts4glass {
inline constexpr unsigned variant(unsigned ps) noexcept {
    switch (ps) {
    case 0x50a0c548: return 16; // InstancedWindow, TEXCOORD0
    case 0xa4f16ed4: return 17; // InstancedWindow, TEXCOORD1
    case 0x5a095c03: return 18; // instancedFences
    case 0x8aa9498c: return 19; // StairRailings
    default: return 0;
    }
}
inline constexpr unsigned frameLayout(unsigned vs) noexcept {
    switch (vs) {
    case 0xf02caa9e: case 0x8a575695: case 0x71876215:
    case 0x717f25f8: case 0x7ffe47f9: case 0x330b50b9:
    case 0xf9b36c88: case 0x728665f0: case 0xbb9088f6: return 16;
    case 0xb6e30b18: case 0x2aa39cfb: case 0xb59947f3:
    case 0xe56fc360: case 0x345a5544: case 0xcdb53e62:
    case 0x26a1742e: case 0xa75aa7a5: case 0xe789cf42: return 17;
    case 0x0906dd74: case 0x60a0c8ca: case 0xb493f06e: return 18;
    case 0xa5b19edf: case 0x74250b33: case 0xc253e3b0:
    case 0xcdbad7c7: case 0xc03c871e: case 0x01d0d330: return 19;
    default: return 0;
    }
}
inline constexpr bool frame(unsigned vs, unsigned ps) noexcept {
    const unsigned id = ps ? variant(ps) : frameLayout(vs);
    return id && frameLayout(vs) == id; // ps == 0 is for VS registration only
}
inline constexpr bool opaque(unsigned vs, unsigned ps) noexcept {
    // No discard, no blend in the corresponding draws. The two other
    // fd753107 layouts already have a TEXCOORD6 witness in gather/scene.h.
    return (ps == 0x361d8227 && frameLayout(vs) == 17) ||
           (ps == 0x12fa9378 && frameLayout(vs) == 19) ||
           (ps == 0xfd753107 && vs == 0x0906dd74);
}
inline constexpr unsigned pane(unsigned vs, unsigned ps) noexcept {
    // Separate from frame(), even for those transparent passes writing Z.
    switch (ps) {
    case 0x5812e746: return (vs == 0xe91ba2b2 || vs == 0xb85b4a28 || vs == 0x0bb46136) ? 1 : 0;
    case 0xf2000129: return (vs == 0x5f6478ce || vs == 0x785a19c6 || vs == 0x2c831a9f) ? 2 : 0;
    case 0xd0b370cc: return (vs == 0x938bd421 || vs == 0x87c8e9af || vs == 0xcf5d68e6) ? 3 : 0;
    case 0x2b51f660: return vs == 0x08f2f823 ? 4 : 0;
    case 0x8dc1cda2: return vs == 0x08f2f823 ? 5 : 0;
    case 0xe1fb7e8b: return vs == 0x0977ad64 ? 6 : 0;
    case 0x653b29a7: return vs == 0xe04e2fe8 ? 7 : 0;
    case 0x9bb19b93: return vs == 0xe04e2fe8 ? 8 : 0;
    case 0xe57e0ef6: return vs == 0xd12b2503 ? 9 : 0;
    // PhongAlpha sections of appliances (including the shower glass). The
    // Dirty variant adds TEXCOORD4.zw in the same register as TEXCOORD2.xy.
    case 0xf1d993c4: return vs == 0x5f3c4329 ? 11 : 0;
    case 0xfd9d43e4: return vs == 0xb4978cf7 ? 12 : 0;
    case 0xfb0fcaab: return vs == 0x0e72da0f ? 13 : 0;
    case 0x679365b3: return vs == 0x0cc38fa0 ? 14 : 0;
    // The alpha-tested permutations place the threshold in cb0[0].x,
    // shifting all following material constants by one row.
    case 0x4f099c11: return vs == 0x5f3c4329 ? 15 : 0;
    case 0xcdf03d39: return vs == 0xb4978cf7 ? 16 : 0;
    case 0x10b7b281: return vs == 0x0e72da0f ? 17 : 0;
    case 0xf93fb3b3: return vs == 0x0cc38fa0 ? 18 : 0;
    case 0x9fc67ab3: return (vs == 0x03f3741b || vs == 0x19753067 ||
                             vs == 0x5cad46e0 || vs == 0xc86cf0be) ? 10 : 0;
    default: return 0;
    }
}
} // namespace ts4glass
