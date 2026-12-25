#ifndef GARDEN_HYDRO_LAYER
#define GARDEN_HYDRO_LAYER
#include "encoding.hlsli"

Texture2D<float4> hydroTex:register(t7);

// Use final opaque depth as a veto. Water did not write that depth. A
// FlatMirror did, so only accept it when the two independent W values agree.
bool hydroVisible(float signedW,float opaqueW) {
    float z=abs(signedW);
    if (!(z>.01f && z<1.e4f)) return false;
    float tol=max(.002f,z*.0009f);
    if (signedW<0.f) return opaqueW>0.f && abs(z-opaqueW)<=tol;
    return opaqueW<0.f || z<=opaqueW+tol;
}
float hydroDepth(uint2 pixel,float opaqueW) {
    if ((hasMaterial&8u)==0) return 0.f;
    float z=hydroTex[pixel].x;
    return hydroVisible(z,opaqueW)?abs(z):0.f;
}
bool hydroCovered(uint2 pixel,float opaqueW) {
    return hydroDepth(pixel,opaqueW)>0.f;
}
#endif
