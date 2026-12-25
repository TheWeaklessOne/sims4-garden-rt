// The passes of glow.hlsli and a second pair of composition shaders which add
// this light. dxr/screen_rt.hlsl compiled on its own is not changed by it, so
// a frame without the setting runs exactly the former bytecode.
#define TS4_GLOW 1
#define composeScreen composeGlow
#define composeLive composeGlowLive
#include "../dxr/screen_rt.hlsl"
