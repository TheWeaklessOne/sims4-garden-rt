#pragma once

// The fixed shaders of the private motion passes. The build bakes them with
// tools/bake.py, so the first Sim or tree in view does not run the HLSL
// compiler on a recording thread.
#include "capture.h"
#include <generated/replay_baked.h>

namespace ts4motion::detail {
// type is the tangent layout for a Sim, the foliage variant for a plant.
inline garden_baked::Blob program(bool plant,int type,bool pixel) {
    if(type<0||type>=(plant?windLayouts:2))return {};
    static_assert(garden_baked::sourceId(gpu::selectHlsl)==garden_baked::selectSource);
    static_assert(garden_baked::sourceId(poseShader)==garden_baked::poseSource);
    static_assert(garden_baked::sourceId(windShader)==garden_baked::windSource);
    static_assert(garden_baked::replayWindLayouts==windLayouts);
    return garden_baked::replay[plant][type][pixel];
}
} // ts4motion::detail
