#pragma once
#include <cmath>

// TS4 DX11 RenderSystemCbuffer, b2, 18 float4 registers (layout 94397955).
// WorldToClip is c1..4. LocalToClip is c5..8 and takes world - c0.xyz.
// The vertex shaders use dp4 for each output component, so these are rows.
// The caller must select the main depth/viewport. A second perspective
// camera (e.g. a mirror) need not be distinguishable from its constants.
inline bool ts4_valid(const float *curr) {
    if (!curr) return false;
    for (int i = 0; i < 36; ++i) {
        if (i != 3 && !(std::abs(curr[i]) < 1e8f)) return false;
    }
    const float *w = curr + 4, *m = curr + 20;
    // Clip w must vary with position. Reject affine and oblique projections.
    const auto dot = [m](int a, int b) {
        double d = 0;
        for (int k = 0; k < 3; ++k)
            d += double(m[4*a+k]) * m[4*b+k];
        return d;
    };
    const double x = dot(0,0), y = dot(1,1), z = dot(2,2), t = dot(3,3);
    if (t < 0.95 || t > 1.05 || x < 0.001 || y < 0.001 ||
        x > 1e5 || y > 1e5 || std::abs(m[11]) < 1e-6f ||
        std::abs(m[3]) > 0.01 || std::abs(m[7]) > 0.01 ||
        std::abs(m[15]) > 0.01) return false;
    if (std::abs(dot(0,1)) > 0.02 * std::sqrt(x*y) ||
        std::abs(dot(0,3)) > 0.1 * std::sqrt(x*t) ||
        std::abs(dot(1,3)) > 0.1 * std::sqrt(y*t) ||
        z*t - dot(2,3)*dot(2,3) > 1e-6) return false;
    // Check agreement of absolute and camera-relative transforms.
    for (int r = 0; r < 16; r += 4) {
        double delta = w[r+3] - double(m[r+3]), scale = 0;
        for (int k = 0; k < 3; ++k) {
            if (std::abs(w[r+k] - m[r+k]) > 0.001) return false;
            const double term = double(w[r+k]) * curr[k];
            delta += term;
            scale += std::abs(term);
        }
        if (std::abs(delta) > 0.01 + scale * 1e-5) return false;
    }
    return true;
}

