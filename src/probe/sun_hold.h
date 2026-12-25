#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// Include after probe/native.h. One state per SurfaceWorld. Keep SunHold out
// of Capture, so unrelated atlas and diagnostic paths retain their contract.
namespace gardenrt {
struct SunHold {
    uint64_t epoch{}, stamp{}, last{};
    float gain{};
    bool pending{};
    // 24 frames are the existing probe lifetime. 33 covers one more 8-frame
    // cycle plus execution jitter. Never renew a stamp on replay or failure.
    template<unsigned limit = 33, bool strict = false>
    float sample(uint64_t generation, uint64_t f, bool effects, float solar,
                 const ts4probe::Light& light, float (&toLight)[3]) noexcept {
        static_assert(limit >= 24 && limit <= 90);
        if (!generation || !effects || !(solar > 0.f && solar <= 1.f)) {
            *this = {};
            return 0.f;
        }
        // A held fallback must not predate the first Present of a new source.
        if (generation != epoch || f < last) {
            epoch = generation;
            stamp = f;
            gain = 0.f;
            pending = true;
        }
        last = f;
        if (light.frame <= f && f - light.frame <= 24 &&
            (light.frame >= stamp || (!strict && pending && light.valid))) {
            // decoded() sets rawLength only after checking RGB and direction.
            // A complete, camera-valid main-pass sample rejected by the
            // shadow-sign check is unsafe. Expired latest() also sets valid
            // false, hence the age check above.
            if (light.valid || (light.cameraValid && light.rawLength > 0.f)) {
                float measured = 0.f;
                const auto& c = light.color;
                const float energy = .2126f*c[0] + .7152f*c[1] + .0722f*c[2];
                if (light.valid && light.toLight[1] > .02f && std::isfinite(energy) && energy > 0.f) {
                    measured = std::min(energy, 1.f);
                    std::copy_n(light.toLight, 3, toLight);
                }
                // Keep the normal probe output across camera cuts. Do not
                // extend it past validity unless this source acquired it.
                if (light.frame < stamp) return solar * measured;
                stamp = light.frame;
                gain = measured;
                pending = false;
            }
        }
        if (f - stamp > limit) gain = 0.f;
        return solar * gain;
    }
};
}
