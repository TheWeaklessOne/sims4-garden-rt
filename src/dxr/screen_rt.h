#pragma once
#include <cstdint>
#include <cstdio>
#include "../lamps/packet.h"

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11Texture2D;
struct ID3D11ShaderResourceView;

namespace ts4dxr {

struct ScreenOptions {
    std::uint32_t effects=7;   // 1 contact AO, 2 glossy reflections, 4 diffuse color transfer
    std::uint32_t debug=0;     // 0..13, the list is in AGENTS.md
    std::uint32_t samples=4;   // 1..16 cosine samples shared by AO and one bounce
    std::uint32_t step=2;      // 1 full, 2 half with edge-aware reconstruction
    float aoRadius=.85f, aoStrength=.35f;
    float reflectionDistance=24.f, reflectionStrength=.18f;
    float indirectDistance=3.f, indirectStrength=.24f;
    float rayBias=.003f, relativeTolerance=.0025f;
    float jitterX=0, jitterY=0; // camera matrix is unjittered. Positive screen pixels right/down.
    std::uint32_t history=90;   // maximum age of off-screen per-triangle color, 0 to disable
    std::uint32_t reflectMask=(1u<<1)|(1u<<2)|(1u<<3)|(1u<<4)|(1u<<5)|(1u<<7); // terrain only with a measured wet surface
    float sunStrength=0.f;                // 0..1. Independent of effects bits, off by default
    float sun[3]={0.f,1.f,0.f};          // world direction towards the source
    float sunAngle=.027f;                // angular radius in radians
    float sunDistance=3.f;               // maximum distance to contact caster
    std::uint32_t sunSamples=3;          // 1..8, debug 10=visibility, 11=PCF, 12=lit bounce
    float sunSoftening=0.f;              // 0..1 native cascade edge correction; debug 13
    float sunBounce=1.f;                 // 0..4, scales only the measured lit secondary contribution
    float glow=0.f;                      // 0..2, extra radiance of proven light sources in reflections
    float emission=0.f;                  // 0..2, light of neon, signs and screens on the things around them, 0 = no pass at all
    float emissionLit=1.f;               // 0..1, share for neon and lit panels by day. A running screen keeps its light
    float fire=0.f;                      // 0..2, light of burning candles and fireplaces, 0 = none
    float fireClock=0.f;                 // 0..1000 s, time of their flicker. Stands while the game does
};

// What the list of glowing shapes cost the render thread, for the report.
struct GlowCounts {
    std::uint32_t faces=0,lights=0,used=0;       // of the list in use, used = sent to the card this frame
    std::uint32_t buildUs=0,buildFrames=0;       // the last finished list, over how many frames
    std::uint32_t frameUs=0,maxFrameUs=0;        // choosing and building together. The reader clears the largest
    std::uint64_t builds=0,restarts=0,longFrames=0,frames=0; // longFrames took more than 300 us
    bool pending=false;                          // a newer list is in the making
};

struct ScreenFrame {
    ID3D11DeviceContext* ctx=nullptr;        // immediate with input/output views unbound
    ID3D11Texture2D* color=nullptr;          // pre-HUD, single-sample RGBA16_FLOAT, byte-domain LDR
    ID3D11ShaderResourceView* depth=nullptr; // single-sample raw device Z R32_FLOAT, e.g. TS4Depth
    const float* camera=nullptr;            // TS4 valid camera[72], unjittered
    const float* xyz=nullptr;               // unindexed world XYZ triples
    const std::uint32_t* tags=nullptr;       // one per triangle (1 floor,2 wall,3 counter,4 static,5 ground,6 moving,7 road,8 leaves,9 restored wall)
    std::uint32_t vertexCount=0;             // xyz.size() / 3
    std::uint64_t geometryId=0;              // change when positions, order, tags or lot change
    std::uint64_t frame=0;                   // monotonically increasing, for history expiry
    std::uint32_t staticTriangles=0;         // optional static prefix before dynamic triangle suffix
    std::uint64_t staticVersion=0;           // independent revision for this prefix
    ID3D11Texture2D* material=nullptr;        // optional material_capture.h R8G8B8A8_UNORM, single sample
    bool hasPCF=false;                      // material->packed(): upper G bits carry stock shadow visibility
    ID3D11Texture2D *lighting=nullptr,*hydro=nullptr,*glass=nullptr;
    const ts4lamps::Packet* lamps=nullptr;
    bool reflectionMotion=false,hasMirror=false;
    std::uint64_t epoch=0;
    bool invalidate=false;
    // Optional results of work done outside the render thread. The defaults
    // keep every check inside render().
    bool staticChecked=false;                 // prefix is finite and bounded, tags are 1..9
    const std::uint32_t* staticKeep=nullptr;  // per static triangle, 1 = same index, tag and floats as in staticKeepFrom
    std::uint64_t staticKeepFrom=0;           // staticVersion the mask was computed against, same key space
    std::uint32_t staticKept=0;               // number of ones
    // material_capture.h roomTexture(), R11G11B10_FLOAT. Stock light of the
    // surface without the sun. Lamp shadows take their share from it.
    ID3D11Texture2D* room=nullptr;
    GlowCounts* glow=nullptr;                 // optional, filled by render()
    // All lamps of the lot for the light of neon, or null for those of lamps.
    const ts4lamps::Emitter* lampList=nullptr;std::uint32_t lampListCount=0;
};

class ScreenBackend {
public:
    ScreenBackend() noexcept = default;
    ~ScreenBackend() noexcept;
    ScreenBackend(const ScreenBackend&) = delete;
    ScreenBackend& operator=(const ScreenBackend&) = delete;
    bool init(ID3D11Device*, std::uint32_t width, std::uint32_t height) noexcept;
    // Borrowed return, same dimensions as inputs. Null = caller keeps original color.
    ID3D11ShaderResourceView* render(const ScreenFrame&, const ScreenOptions& = {}) noexcept;
    ID3D11Texture2D* texture() const noexcept;
    ID3D11ShaderResourceView* reflectionMotion() const noexcept;
    // Borrowed from the last successful render. Cropped to the active raster.
    // Unavailable guides (including missing layer vetoes) disable the assist.
    ID3D11ShaderResourceView* materialGuide() const noexcept;
    ID3D11ShaderResourceView* glassGuide() const noexcept;
    ID3D11ShaderResourceView* hydroGuide() const noexcept;
    std::uint32_t inputs() const noexcept;
    std::uint32_t retained() const noexcept;
    bool broken() const noexcept;
    const char* error() const noexcept { return message_; }
    void reset() noexcept;

private:
    struct State;
    State* state_ = nullptr;
    char message_[384]{};
};

} // namespace ts4dxr
