#pragma once

// Include after guide.h. All per-list metadata follows FinishCommandList
// transfer into the object that is actually executed. Recording order alone
// cannot identify a pre-HUD boundary on TS4's deferred workers.
#include "compose.h"
#include "scaleform.h"
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>

namespace ts4screen {
namespace detail {
using Command = reshade::api::command_list;
using List = Batch<Surface>;
using Displaced = std::vector<Surface>; // declare before the lock, released after it
// ExecuteCommandList may run the same immutable list again, so its metadata
// stays until ReShade reports the reset or destruction of that list.
struct Entry {
    static constexpr uint64_t never = ~uint64_t(0);
    List batch;
    uint64_t executed = never; // Present counter of the last execution
    bool views = true;
    void release(Displaced& old) {
        for (auto* s : {&batch.world, &batch.post, &batch.hud[0], &batch.hud[1], &batch.finalBlit}) retire(*s, &old);
        batch.view = nullptr;
        views = false;
    }
};

struct Stats {
    uint64_t lists = 0, worlds = 0, posts = 0, markers = 0, matches = 0;
    uint64_t early = 0, scaled = 0, hidden = 0, written = 0, errors = 0;
    uint64_t dispatches = 0, stretches = 0, lastFrame = 0;
    uint64_t materialPass = 0, guideCopies = 0, guideErrors = 0, guideMotion = 0;
    uint32_t firstVs = 0, firstPs = 0, firstAt = 0, lastCS = 0;
    uint64_t acceptedPrefix = 0, rejects[static_cast<unsigned>(Result::LateWorld)+1]{};
    uint64_t badPrefix = 0, badTarget = 0, mixed = 0, badFrame = 0;
    uint64_t layers = 0, late = 0, lateFrame = 0;
    uint64_t worldFrames = 0, worldFrame = ~uint64_t(0), noHudFrames = 0;
    uint32_t badAt = 0, badVs = 0, badPs = 0;
    Image world{}, post{}, hud{}, stretchIn{}, stretchOut{};
    Result result = Result::Pending;
    Transfer transfer = Transfer::Ready;
    HRESULT hr = S_OK;
    D3D11_TEXTURE2D_DESC color{};
    bool sameDevice = false;
};
static std::mutex gate;
static Command* immediate = nullptr;
static Size nativeExtent{};
static std::map<Command*,Entry> lists;
static uint64_t presents = 0;
static std::map<uint64_t,uint32_t> kernels;
static HashSet interfaceShaders;
static Sequence<Surface> seq;
static Stats stats;
static Composer compositor;
static std::atomic<bool> enabled = false;

struct Inside {
    bool old = guide::inside;
    Inside() { guide::inside = true; }
    ~Inside() { guide::inside = old; }
};

inline List& recording(Command* c, Displaced& old) { // gate held
    auto& entry = lists[c];
    if (entry.executed != Entry::never) { entry.release(old); entry = {}; } // reused address
    return entry.batch;
}
inline bool interested(uint32_t hash) {
    return hash == 0x8c42e941 || hash == 0x209019ea || hash == 0x15414dad || hash == 0x686aaa4a;
}
} // namespace detail

static void initCS(uint64_t id, unsigned hash) {
    if (!detail::interested(hash)) return;
    std::lock_guard lock(detail::gate);
    detail::kernels[id] = hash;
}
static void initVS(uint32_t hash, const void* code, size_t size) {
    if (detail::scaleformVertex(code, size)) detail::interfaceShaders.add(hash);
}
static void eraseCS(uint64_t id) {
    std::lock_guard lock(detail::gate);
    detail::kernels.erase(id);
}
static void stop() {
    using namespace detail;
    enabled = false;
    { // Move references out from under the registry lock before releasing.
        std::map<Command*,Entry> old;
        Sequence<Surface> previous;
        std::lock_guard lock(gate);
        immediate = nullptr;
        lists.swap(old);
        previous = std::move(seq);
        seq = {};
        nativeExtent = {};
    }
    compositor.clear();
}
static void start(detail::Command* c, uint32_t w, uint32_t h) {
    using namespace detail;
    stop();
    std::lock_guard lock(gate);
    immediate = c;
    nativeExtent = {w,h};
    stats = {};
    enabled = c && w && h;
}
static void reset(detail::Command* c) {
    if (!detail::enabled) return;
    decltype(detail::lists)::node_type entry;
    std::lock_guard lock(detail::gate);
    entry = detail::lists.extract(c);
}
static void present() {
    if (!detail::enabled) return;
    detail::Sequence<detail::Surface> old;
    detail::Displaced stale;
    std::lock_guard lock(detail::gate);
    // Do not keep game views for a list which is neither repeated nor
    // destroyed. Its draws are still remembered and still invalidate a frame.
    ++detail::presents;
    for (auto i = detail::lists.begin(); i != detail::lists.end();) {
        auto& entry = i->second;
        const bool idle = entry.executed != detail::Entry::never && detail::presents - entry.executed > 8;
        if (idle && entry.views) entry.release(stale);
        // Beyond the limit a list becomes unknown, and submit() treats an
        // unknown list as drawing over everything recorded so far.
        if (idle && detail::lists.size() > 2048) i = detail::lists.erase(i); else ++i;
    }
    if (detail::seq.scene.valid() && !detail::seq.consumed) ++detail::stats.noHudFrames;
    old = std::move(detail::seq);
    detail::seq.clear();
}

static void draw(detail::Command* c, uint32_t n, bool indexed,
                 uint32_t vs, uint32_t ps, bool sceneDepth, uint32_t=1) {
    using namespace detail;
    if (!enabled.load(std::memory_order_relaxed) || guide::inside || !guide::run || !n || !c) return;
    const auto r = role(vs, ps, n, indexed, interfaceShaders.has(vs));
    const bool ui = r == Role::Interface;
    auto ctx = reinterpret_cast<ID3D11DeviceContext*>(c->get_native());
    Ptr<ID3D11RenderTargetView> view;
    if (ui && ctx) ctx->OMGetRenderTargets(1, &view, nullptr);
    bool began = false, mesh = false;
    Displaced old;
    {
        std::lock_guard lock(gate);
        if (!enabled) return;
        if (c == immediate) retire(seq.cleanOutput, &old);
        else {
            auto& b = recording(c, old);
            if (ui && view && b.view == view.Get()) { b.repeat(ps); return; }
            if (ui) b.view = view.Get();
            // Most shadow and reflection draws never bind a scene-sized DSV.
            // Reject those before querying views and descriptors on worker threads.
            mesh = !ui && indexed && sceneDepth && b.wantsMesh();
            if (!mesh && ((r == Role::World && !sceneDepth && !b.uiCount) || !b.needTarget(r))) {
                b.draw(vs, ps, r, Surface{}, nativeExtent, 0, &old);
                return;
            }
            began = b.uiCount;
        }
    }
    if (c == immediate) {
        // The interface has always been recorded on workers. If it ever comes
        // here first, it is already part of the image we would capture.
        if (!ui || colorTarget(ctx).texture != nativeExtent) return;
        std::lock_guard lock(gate);
        seq.poisoned = true;
        return;
    }
    auto surface = ui ? colorTarget(ctx) : boundTarget(ctx);
    if (began && !surface.id) surface = colorTarget(ctx);
    const auto src = ctx && r == Role::Blit ? sourceId(ctx, false) : 0;
    std::lock_guard lock(gate);
    if (enabled) {
        auto& b = recording(c, old);
        if (mesh) b.mesh(surface, nativeExtent);
        b.draw(vs, ps, r, std::move(surface), nativeExtent, src, &old);
    }
}

static bool dispatch(detail::Command* c, uint32_t, uint32_t, uint32_t) {
    using namespace detail;
    if (!enabled || guide::inside || !guide::run || !c) return false;
    auto ctx = reinterpret_cast<ID3D11DeviceContext*>(c->get_native());
    if (!ctx) return false;
    Ptr<ID3D11ComputeShader> cs;
    ctx->CSGetShader(&cs, nullptr, nullptr);
    uint32_t hash = 0;
    Displaced old;
    {
        std::lock_guard lock(gate);
        ++stats.dispatches;
        if (c == immediate) retire(seq.cleanOutput, &old);
        auto it = kernels.find(uint64_t(cs.Get()));
        if (it == kernels.end()) return false;
        hash = it->second;
        stats.lastCS = hash;
    }
    Ptr<ID3D11ShaderResourceView> source;
    Ptr<ID3D11UnorderedAccessView> dest;
    ctx->CSGetShaderResources(0, 1, &source);
    ctx->CSGetUnorderedAccessViews(0, 1, &dest);
    auto a = inspect(source.Get()), b = inspect(dest.Get());
    std::lock_guard lock(gate);
    if (!enabled || !a.valid() || !b.valid()) return false;
    stats.stretchIn = a;
    stats.stretchOut = b;
    if (hash == 0x209019ea || hash == 0x686aaa4a) {
        ++stats.stretches;
        if (b.active == nativeExtent && a.id != b.id) {
            if (c == immediate) { seq.scaled = b; seq.scaleSource = a.id; }
            else recording(c, old).scale(hash, a.id, b);
        }
    }
    return false;
}

template<typename Evaluate>
static bool applyStage(detail::Command* c, detail::Stage<detail::Surface>& x,
                       uint64_t frame, Evaluate&& evaluate) {
    using namespace detail;
    Inside protectedDraw;
    auto ctx = reinterpret_cast<ID3D11DeviceContext*>(c->get_native());
    auto result = compositor.apply(ctx, x, frame, std::forward<Evaluate>(evaluate));
    {
        std::lock_guard lock(gate);
        stats.transfer = result;
        stats.hr = compositor.status();
        stats.color = compositor.colorDesc();
        stats.sameDevice = compositor.sameDevice();
        stats.materialPass = compositor.eventDraws();
        stats.guideCopies = compositor.eventSeeds();
        stats.guideErrors = compositor.eventErrors();
        stats.guideMotion = compositor.eventMoving();
        if (result == Transfer::Applied) ++stats.written;
        else ++stats.errors;
    }
    return result == Transfer::Applied;
}

template<typename Evaluate>
static bool submit(detail::Command* c, detail::Command* sc, uint64_t frame, Evaluate&& evaluate) {
    using namespace detail;
    if (!enabled || guide::inside || !guide::run || !c || !sc) return false;
    Stage<Surface> x;
    List b;
    Displaced old;
    decltype(lists)::node_type finished, replaced;
    {
        std::lock_guard lock(gate);
        if (!enabled) return false;
        if (c != immediate) {
            finished = lists.extract(sc);
            replaced = lists.extract(c);
            // An empty record says "seen, no draws", unlike a missing one.
            if (finished) { finished.key() = c; lists.insert(std::move(finished)); }
            else lists.try_emplace(c);
            return false;
        }
        ++stats.lists;
        const auto recorded = lists.find(sc);
        if (recorded == lists.end()) {
            // Recorded before the start, or forgotten. It may contain any draw.
            retire(seq.cleanOutput, &old);
            return false;
        }
        recorded->second.executed = presents;
        b = recorded->second.batch;
        if (b.world.valid()) {
            ++stats.worlds; stats.world = b.world;
            if (stats.worldFrame != frame) { ++stats.worldFrames; stats.worldFrame = frame; }
        }
        if (b.post.valid()) { ++stats.posts; stats.post = b.post; }
        if (b.firstMarker) {
            ++stats.markers;
            stats.firstAt = b.firstMarker; stats.firstVs = b.firstVs; stats.firstPs = b.firstPs;
            stats.hud = b.hud[0]; stats.lastFrame = frame;
            stats.layers += b.layers;
        }
        const bool late = seq.late;
        const auto r = seq.execute(frame, std::move(b), nativeExtent, x, &old);
        if (seq.late && !late) { ++stats.late; stats.lateFrame = frame; }
        if (r != Result::Pending) stats.result = r;
        if (r != Result::Accepted) {
            if (r != Result::Pending) ++stats.rejects[static_cast<unsigned>(r)];
            if (r == Result::UnsafeList) {
                stats.badPrefix += !b.prefix;
                stats.badTarget += seq.poisoned;
                stats.mixed += b.mixed || b.foreign || b.scaleSource;
                stats.badFrame = frame;
                stats.badAt = b.badAt; stats.badVs = b.badVs; stats.badPs = b.badPs;
            }
            return false;
        }
        ++stats.matches;
        stats.early += x.early;
        stats.acceptedPrefix += x.early && b.firstVs != 0x865b085c;
        stats.scaled += x.scaled;
    }
    return applyStage(c, x, frame, std::forward<Evaluate>(evaluate));
}

// Caller first checks dst == current back buffer and both subresource indices
// are zero. Return value describes reconstruction, never swallow the game copy.
template<typename Evaluate>
static bool beforeCopy(detail::Command* c, uint64_t frame, uint64_t source,
                       const reshade::api::subresource_box* sourceBox,
                       const reshade::api::subresource_box* destinationBox,
                       Evaluate&& evaluate) {
    using namespace detail;
    if (!enabled || guide::inside || !guide::run || !c || !source) return false;
    Stage<Surface> x;
    {
        std::lock_guard lock(gate);
        const auto full = [](const reshade::api::subresource_box* b) {
            return !b || (!b->left && !b->top && !b->front && b->right == nativeExtent.width &&
                          b->bottom == nativeExtent.height && b->back == 1);
        };
        if (!enabled || c != immediate || !full(sourceBox) || !full(destinationBox) ||
            !seq.hidden(frame, source, nativeExtent, x)) return false;
        ++stats.matches; ++stats.hidden; stats.scaled += x.scaled;
        stats.result = Result::Accepted; stats.lastFrame = frame;
        stats.hud = x.hud;
    }
    return applyStage(c, x, frame, std::forward<Evaluate>(evaluate));
}

// A frame without a matching list never entered reconstruct(). Do not
// report a previous successful evaluation as the cause of this frame's skip.
static const char* missed(uint64_t f, const char* callbackStatus) {
    using namespace detail;
    std::lock_guard lock(gate);
    if (stats.lastFrame != f) return stats.worldFrame == f ? "no-hud" : "no-screen";
    if (stats.result != Result::Accepted) return text(stats.result);
    if (stats.transfer == Transfer::Callback && callbackStatus) return callbackStatus;
    if (stats.transfer != Transfer::Applied) return text(stats.transfer);
    return "no-submit";
}

static void report(FILE* f) {
    using namespace detail;
    if (!f) return;
    Stats s;
    { std::lock_guard lock(gate); s = stats; }
    std::fprintf(f,"materialEvent eligible=%llu copies=%llu errors=%llu moving=%llu\n",
        s.materialPass,s.guideCopies,s.guideErrors,s.guideMotion);
    std::fprintf(f, "screen frame=%llu lists=%llu world=%llu post=%llu hud=%llu matched=%llu early=%llu "
        "scaled=%llu written=%llu errors=%llu hidden=%llu result=%s transfer=%s hr=%08x first=%08x/%08x@%u "
        "dispatch=%llu stretch=%llu cs=%08x",
        s.lastFrame, s.lists, s.worlds, s.posts, s.markers, s.matches, s.early, s.scaled, s.written,
        s.errors, s.hidden, text(s.result), text(s.transfer), unsigned(s.hr), s.firstVs, s.firstPs, s.firstAt,
        s.dispatches, s.stretches, s.lastCS);
    auto dump = [&](const char* key, Image i) {
        std::fprintf(f, " %s=%llx/%llx:%ux%u(%ux%u)/%u/%u", key, i.id, i.depthId,
            i.active.width, i.active.height, i.texture.width, i.texture.height, i.format, i.samples);
    };
    dump("scene", s.world); dump("post", s.post); dump("ui", s.hud);
    if (s.color.Width) std::fprintf(f, " color=%ux%u/%u/%u mips=%u array=%u bind=0x%x ownerEqDevice=%d",
        s.color.Width, s.color.Height, s.color.Format, s.color.SampleDesc.Count, s.color.MipLevels,
        s.color.ArraySize, s.color.BindFlags, int(s.sameDevice));
    if (s.lastCS) { dump("csSrc", s.stretchIn); dump("csDst", s.stretchOut); }
    std::fputc('\n', f);
    std::fprintf(f,"screenGate worldFrames=%llu noHudFrames=%llu dynamicPrefix=%llu badPrefix=%llu badTarget=%llu mixed=%llu "
        "badFrame=%llu interfaceShaders=%u layers=%llu late=%llu lateFrame=%llu failedDraw=%08x/%08x@%u",
        s.worldFrames,s.noHudFrames,s.acceptedPrefix,s.badPrefix,s.badTarget,s.mixed,s.badFrame,interfaceShaders.size(),s.layers,s.late,s.lateFrame,
        s.badVs,s.badPs,s.badAt);
    for (unsigned i=unsigned(Result::Duplicate); i<=unsigned(Result::LateWorld); ++i)
        std::fprintf(f," %s=%llu",text(Result(i)),s.rejects[i]);
    std::fputc('\n',f);
}
} // namespace ts4screen
