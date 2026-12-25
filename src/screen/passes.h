#pragma once

// TS4 DX11 command-list role recognition. The replay test uses the same
// state machine as the live hooks. No timing assumptions across worker threads.
#include <array>
#include <cstdint>
#include <cmath>
#include <utility>
#include <algorithm>
#include <vector>

namespace ts4screen::detail {

struct Size {
    uint32_t width = 0, height = 0;
    bool operator==(const Size&) const = default;
    explicit operator bool() const { return width && height; }
};

struct Image {
    uint64_t id = 0, depthId = 0;
    Size texture, active;
    uint32_t samples = 0, format = 0;
    bool valid() const {
        return id && texture && active && active.width <= texture.width &&
               active.height <= texture.height && samples;
    }
    bool inside(Size out) const {
        // A 1-2 px alignment difference is expected with some scale ratios.
        if (!valid() || !out || active.width > out.width || active.height > out.height ||
            active.width * 4 < out.width || active.height * 4 < out.height) return false;
        const double ratio = double(out.width) / out.height;
        return std::abs(double(active.width) - ratio * active.height) <= 4.0;
    }
};

enum class Role : uint8_t {
    Other, World, Hsv, Bloom, DoF, Blit, Interface
};

// ui tells whether the vertex shader belongs to Scaleform, see scaleform.h.
// These are screen layers and must execute *after* reconstruction, even when
// they are tied to an object in world space.
inline Role role(uint32_t vs, uint32_t ps, uint32_t n, bool indexed, bool ui) {
    if (ui) return Role::Interface;
    if (indexed) {
        switch (vs) {
        case 0x861a4265: case 0x900d7167: case 0x4982ab03: // terrain, road, lot
        case 0xcea485bc: case 0x06324df5: case 0x1ab8cd6c: // walls, floors
        case 0x05a7b3de: case 0x01eff601: case 0x0f336a2e: // counters, skin
        case 0x0fd5ef02: case 0x638790b0: return Role::World;
        default: break;
        }
    } else if (n == 4) {
        if (vs == 0xf26b682e && (ps == 0x0e990462 || ps == 0x2d25c689)) return Role::DoF;
        if (vs == 0xd7ce9cbb && ps == 0x17e9ef22) return Role::Bloom;
        if (vs == 0x72eec642 && ps == 0xa301c7ec) return Role::Hsv;
        // PseudoResolution, Balanced 1485x835: the last draw after DoF is
        // an ordinary texture stretch. Earlier draws of the same shader are
        // internal bloom copies. Confirm the full resource chain below.
        if (vs == 0xaad06f26 && ps == 0xe654386f) return Role::Blit;
        if ((vs == 0x45c9789c && (ps == 0xaed23814 || ps == 0x6e2368c0)) ||
            (vs == 0xd5ed05d2 && ps == 0xed864f52)) return Role::Blit;
    }
    return Role::Other;
}

// A live surface owns views of the game. The state machine runs under a
// mutex, so displaced ones go to the caller, who drops them after unlocking.
template <class Surface>
void retire(Surface& slot, std::vector<Surface>* out) {
    if (out && slot.id) out->push_back(std::move(slot));
    slot = {};
}

template <class Surface>
struct Batch {
    Surface world{}, post{}, finalBlit{};
    std::array<Surface,2> hud{};      // screen-sized targets of interface draws
    // Other large targets used once the interface began, and what drew there.
    enum : uint8_t { ByInterface = 1, ByMesh = 2 };
    std::array<uint64_t,8> side{};
    std::array<uint8_t,8> sideBy{};
    Image scaled{};
    uint64_t scaleSource = 0;
    const void* view = nullptr;       // last target of the interface, compared by address only
    uint32_t count = 0, worldCount = 0, uiCount = 0, scaleHash = 0;
    uint32_t firstVs = 0, firstPs = 0, lastPs = 0;
    uint32_t firstMarker = 0;         // first interface draw into a screen-sized target
    uint32_t badAt = 0, badVs = 0, badPs = 0;
    uint64_t meshTarget = 0;          // colour target of the first mesh drawn over scene depth
    uint32_t meshTries = 0;
    bool hasDoF = false, terminal = false, prefix = true, early = false, mixed = false;
    bool terminalScale = false, layers = false, lostMesh = false, foreign = false;

    // Before the interface begins only the roles of the world pass matter.
    // Afterwards the target of every draw decides whether it is harmless.
    bool needTarget(Role r) const {
        if (r == Role::World) return uiCount || !world.valid();
        return uiCount || r == Role::Interface || r == Role::DoF || r == Role::Bloom || r == Role::Blit;
    }
    bool touches(uint64_t id) const {
        if (id && id == meshTarget && uiCount) return true;
        return id && std::find(side.begin(), side.end(), id) != side.end();
    }
    bool drew(uint64_t id, uint8_t by) const {
        for (size_t i = 0; id && i < side.size(); ++i) if (side[i] == id) return (sideBy[i] & by) != 0;
        return false;
    }
    // World meshes of new packs use shaders missing from role(). One look at
    // their target per list is enough to notice them after the interface. A
    // list which also holds interface draws reads every target anyway.
    bool wantsMesh() const { return uiCount || (!meshTarget && meshTries < 8); }
    void mesh(const Image& image, Size out) {
        if (uiCount) { aside(image, out, ByMesh); return; }
        ++meshTries;
        if (!meshTarget) meshTarget = image.id;
    }
    void bad(uint32_t vs, uint32_t ps) {
        if (!badAt) { badAt = count; badVs = vs; badPs = ps; }
    }
    // A world image covers at least a quarter of the screen on each axis,
    // see Image::inside. Icons and portraits have much smaller targets.
    void aside(const Image& image, Size out, uint8_t by = 0) {
        if (!image.id || image.texture.width * 4 < out.width || image.texture.height * 4 < out.height) return;
        for (size_t i = 0; i < side.size(); ++i) {
            if (side[i] && side[i] != image.id) continue;
            side[i] = image.id;
            sideBy[i] |= by;
            return;
        }
        mixed = true; // too many targets to tell them apart
        lostMesh |= (by & ByMesh) != 0;
    }
    // The interface keeps drawing into the target of its previous draw.
    void repeat(uint32_t ps) { ++count; ++uiCount; lastPs = ps; }

    void draw(uint32_t vs, uint32_t ps, Role r, const Surface& s, Size out, uint64_t source = 0) {
        Surface copy = s;
        draw(vs, ps, r, std::move(copy), out, source, nullptr);
    }
    // s stays with the caller unless it was stored.
    void draw(uint32_t vs, uint32_t ps, Role r, Surface&& s, Size out, uint64_t source,
              std::vector<Surface>* old) {
        if (!count) { firstVs = vs; firstPs = ps; }
        ++count;
        lastPs = ps;
        if (r == Role::Interface) {
            if (++uiCount == 1) early = vs != 0x62010ec2 || ps != 0xb253ed43;
            if (!s.id) return; // no colour target, nothing visible is written
            // An icon or a layer leaves the finished post as it is. Layers in
            // the image of the world itself are caught by Sequence.
            if (s.texture != out) { layers = true; aside(s, out, ByInterface); return; }
            terminal = terminalScale = false;
            if (!firstMarker) firstMarker = count;
            for (auto& h : hud) {
                if (h.id == s.id) return;
                if (!h.id) { h = std::move(s); return; }
            }
            aside(s, out, ByInterface);
            return;
        }
        // A foreign draw recorded ahead of the interface may belong to the
        // world. It cannot be separated from the same command list.
        if (!uiCount) { prefix = false; bad(vs, ps); }
        else if (!s.id) { mixed = true; bad(vs, ps); } // unknown target
        else {
            aside(s, out, r == Role::World ? ByMesh : 0);
            // Another image of screen size may still end up on the screen.
            if (s.texture == out) { foreign = true; bad(vs, ps); }
        }
        terminal = terminalScale = false;
        if (r == Role::World) {
            ++worldCount;
            if (s.depthId && s.inside(out) && !world.valid()) world = std::move(s);
        }
        if (r == Role::DoF || r == Role::Bloom) {
            if (!s.depthId && s.inside(out)) {
                terminal = true;
                hasDoF = r == Role::DoF;
                retire(post, old);
                post = std::move(s);
            }
        }
        if (r == Role::Blit && s.valid() && s.active == out && !s.depthId &&
            source && source != s.id) {
            scale(ps, source, s);
            retire(finalBlit, old);
            finalBlit = std::move(s);
        }
    }

    void scale(uint32_t hash, uint64_t source, Image target) {
        if (!source || !target.valid()) return;
        scaled = target;
        scaleSource = source;
        scaleHash = hash;
        terminalScale = true;
        if (uiCount) mixed = true;
    }
};

enum class Result : uint8_t {
    Pending, Accepted, Duplicate, UnsafeList, MissingWorld, MissingPost, WrongPost,
    WrongHud, WrongSize, MissingStretch, LateWorld
};

inline const char* text(Result r) {
    switch (r) {
    case Result::Pending: return "pending";
    case Result::Accepted: return "matched";
    case Result::Duplicate: return "duplicate";
    case Result::UnsafeList: return "mixed_or_unknown_hud_prefix";
    case Result::MissingWorld: return "no_world_dsv";
    case Result::MissingPost: return "no_terminal_post";
    case Result::WrongPost: return "world_post_disagree";
    case Result::WrongHud: return "hud_target_mismatch";
    case Result::WrongSize: return "unsupported_viewport";
    case Result::MissingStretch: return "unverified_upscale";
    case Result::LateWorld: return "world_after_hud";
    }
    return "unknown";
}

template <class Surface>
struct Stage {
    Surface world{}, scene{}, hud{};
    bool scaled = false, early = false;
};

template <class Surface>
struct Sequence {
    uint64_t frame = ~uint64_t(0);
    Surface world{}, scene{}, cleanOutput{};
    Image scaled{};
    uint64_t scaleSource = 0;
    uint64_t sceneId = 0, outputId = 0; // images of the frame that was already handled
    bool consumed = false, poisoned = false, finished = false, late = false;
    std::vector<uint64_t> painted; // large images with interface layers in this frame
    // The world was drawn on top of a finished frame. Later frames are left
    // to the game until this number.
    static constexpr uint64_t pause = 60;
    uint64_t resume = 0;

    void clear(std::vector<Surface>* old = nullptr) {
        const auto keep = resume;
        retire(world, old); retire(scene, old); retire(cleanOutput, old);
        *this = {};
        resume = keep;
    }

    // Hidden HUD: only use a terminal post or linked fullscreen stretch
    // immediately followed by the confirmed full swap-chain copy. A single
    // later draw, even an unknown overlay, invalidates the clean target.
    bool hidden(uint64_t f, uint64_t source, Size out, Stage<Surface>& dest) {
        if (consumed || poisoned || f < resume || f != frame || !source || source != cleanOutput.id ||
            !cleanOutput.valid() || cleanOutput.texture != out || cleanOutput.active != out ||
            cleanOutput.samples != 1 || !world.valid() || !world.depthId || !scene.valid() ||
            world.id != scene.id || world.active != scene.active || world.samples != scene.samples)
            return false;
        const bool resized = scene.active != out;
        if (resized && (scaleSource != scene.id || source != scaled.id)) return false;
        if (!resized && source != scene.id) return false;
        consumed = finished = true;
        sceneId = scene.id;
        outputId = source;
        dest = {std::move(world), std::move(scene), std::move(cleanOutput), resized, false};
        return true;
    }

    Result execute(uint64_t f, Batch<Surface>&& b, Size out, Stage<Surface>& dest,
                   std::vector<Surface>* old = nullptr) {
        if (f != frame) {
            // Present already cleared the frame, keep what came before any list.
            const bool early = poisoned && frame == ~uint64_t(0);
            clear(old);
            frame = f;
            poisoned = early;
        }
        if (consumed) {
            // World draws of another view (a portrait, a mirror) are fine.
            const auto ours = [&](uint64_t id) { return id && (id == sceneId || id == outputId); };
            if (finished && (ours(b.world.id) || ours(b.post.id) || ours(b.scaled.id) || ours(b.meshTarget) ||
                             b.drew(sceneId, b.ByMesh) || b.drew(outputId, b.ByMesh) || b.lostMesh)) {
                late = true;
                resume = f + pause;
            }
            return b.firstMarker ? Result::Duplicate : Result::Pending;
        }
        const bool onlyLayers = b.count && b.count == b.uiCount && !b.firstMarker &&
            !b.touches(cleanOutput.id);
        if ((b.count && !onlyLayers) || b.scaleSource) retire(cleanOutput, old);
        if (b.uiCount && (b.touches(scene.id) || b.touches(world.id))) b.mixed = true;
        // The world may be drawn into an image which already holds a layer of
        // the interface. Nobody promises that it is cleared or covered.
        for (size_t i = 0; i < b.side.size(); ++i)
            if (b.sideBy[i] & b.ByInterface) painted.push_back(b.side[i]);
        for (auto id : painted) if (id == b.world.id || id == b.post.id) b.mixed = true;
        if (b.firstMarker || b.mixed) {
            consumed = true;
            sceneId = scene.id;
            outputId = scaleSource && scaleSource == scene.id ? scaled.id : scene.id;
            // A full-screen filter may own another target of the same size.
            const bool second = b.hud[1].id && b.hud[1].id == outputId;
            if (b.touches(outputId)) b.mixed = true;
            dest = {std::move(world), std::move(scene), std::move(b.hud[second]), false, b.early};
            if (!b.prefix || b.mixed || b.foreign || poisoned || b.scaleSource || !b.firstMarker) return Result::UnsafeList;
            if (!dest.world.valid() || !dest.world.depthId) return Result::MissingWorld;
            if (!dest.scene.valid()) return Result::MissingPost;
            if (dest.scene.id != dest.world.id || dest.world.active != dest.scene.active ||
                dest.scene.samples != dest.world.samples) return Result::WrongPost;
            if (!dest.hud.valid() || dest.hud.active != out || dest.hud.texture != out ||
                !dest.scene.inside(out)) return Result::WrongSize;
            dest.scaled = dest.scene.active != out;
            if (!dest.scaled) {
                if (dest.hud.id != dest.scene.id || dest.hud.samples != dest.scene.samples ||
                    (dest.hud.depthId && dest.hud.depthId != dest.world.depthId))
                    return Result::WrongHud;
            } else {
                // A lower-resolution world must have handed off to a distinct
                // native HUD target. Never downsample a full-size UI image.
                if (dest.hud.id == dest.scene.id || scaled.id != dest.hud.id ||
                    scaleSource != dest.scene.id || scaled.active != out)
                    return Result::MissingStretch;
            }
            finished = true;
            return f < resume ? Result::LateWorld : Result::Accepted;
        }
        if (b.world.valid() && !world.valid()) world = std::move(b.world);
        if (b.post.valid() && (b.terminal ||
            (b.terminalScale && b.scaleSource == b.post.id && b.scaled.active == out))) {
            retire(scene, old);
            scene = std::move(b.post);
            if (b.terminal && scene.active == out) cleanOutput = scene;
        }
        if (b.terminalScale && b.scaleSource && b.scaled.active == out) {
            scaled = b.scaled;
            scaleSource = b.scaleSource;
            if (b.finalBlit.valid() && b.finalBlit.id == scaled.id && scaleSource == scene.id)
            {
                retire(cleanOutput, old);
                cleanOutput = std::move(b.finalBlit);
            }
        }
        return Result::Pending;
    }
};

} // namespace ts4screen::detail
