#ifndef TS4_REFLECTION_WITNESS
#define TS4_REFLECTION_WITNESS
// The full-resolution compose pass clears every pixel, including early exits.
// A nonzero sample must belong to a current, static, depth-tested planar ray.
// Encoded kind = receiver tag + 16 * (2 * dominant axis + negative side).
RWTexture2D<float4> reflectionMotion : register(u5);

float4 motionWitness(float primaryW, float virtualW, uint kind, float3 incident, float4 premul) {
    // Only the confirmed, upward wet-terrain marker may emit code 37.
    uint tag = kind & 15u;
    if (kind >= 96u || !(tag == 1u || tag == 2u || tag == 3u || tag == 4u || kind == 37u || tag == 7u) ||
        !(primaryW > .01f && primaryW <= 128.f && virtualW > primaryW + .015f && virtualW <= 512.f) ||
        !(premul.a > .035f && premul.a <= 1.f) || !all(isfinite(incident)) || !all(isfinite(premul))) return 0.f;
    // A very remote hit can collapse into the same representable value.
    // Do not publish a nonzero candidate that the consumer cannot resolve.
    if (f32tof16(virtualW) <= f32tof16(primaryW)) return 0.f;

    // DLSS accepts a single vector. Only the visible reflected component can
    // displace it. A dim floor under a bright reflection is different from a
    // bright, textured floor with the same material coefficient.
    const float3 luma = float3(.2126f, .7152f, .0722f);
    float reflected = dot(max(0.f, premul.rgb), luma);
    float surface = dot(max(0.f, incident) * (1.f - premul.a), luma);
    float share = reflected / max(.0001f, reflected + surface);
    float visible = smoothstep(.001f, .015f, reflected);
    float strength = smoothstep(.035f, .20f, premul.a);
    float amount = visible * strength * smoothstep(.36f, .82f, share);
    if (!(amount > .015f)) return 0.f;
    return float4(primaryW, virtualW, amount, float(kind));
}

void emitMotion(uint2 p, float primaryW, float virtualW, uint kind, float3 incident, float4 premul) {
    if ((hasMaterial & 64u) != 0u)
        reflectionMotion[p] = motionWitness(primaryW, virtualW, kind, incident, premul);
}
#endif
