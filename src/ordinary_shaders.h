#pragma once
#include <algorithm>
#include <cstdint>

// Vertex and pixel shaders that the supported game version draws in every session and that need nothing from the mod:
// menus, sky, effects and passes over the whole screen. The report leaves them out, so what it lists is new.
namespace gardenrt {
inline constexpr uint64_t ordinaryShaders[]={
 0x0477daa3822912a7,0x05ea73f521e61489,0x11284ae12fff9683,0x2289e8d893b5f640,0x273f90e391d42811,
 0x2996983a9be089bf,0x2b3af2ef1c6e6eaa,0x2ed2660621e61489,0x301a5e982abf6308,0x301a5e982fff9683,
 0x3180cb9eb253ed43,0x45c9789c6e2368c0,0x45c9789caed23814,0x47000f564b2051f3,0x47000f56b253ed43,
 0x4ee7834e91d42811,0x532b35f781bcf569,0x548bb6255cf10b31,0x5ba5bf8d822912a7,0x62010ec24b2051f3,
 0x62010ec2b253ed43,0x62914ee42abf6308,0x62914ee42fff9683,0x72eec642a301c7ec,0x747404a89be089bf,
 0x7b5854a5b8759860,0x81930d05cede93ec,0x8ca95d7834f65917,0x8e6ebaefdb099540,0x92c60c88923839ff,
 0x92c60c88ed864f52,0x95981257b8759860,0x976ba966cc654ff6,0xa4a1268781bcf569,0xa85c0d6fede7ceab,
 0xb9d25bf561383cca,0xd2bd4ebc34f65917,0xfaef2651ab616777,
};
inline bool ordinary(uint64_t pair){return std::binary_search(std::begin(ordinaryShaders),std::end(ordinaryShaders),pair);}
}
