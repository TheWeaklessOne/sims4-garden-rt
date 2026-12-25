#pragma once
// NVIDIA DLSS on the D3D11 device of the game.
#include <d3d11.h>
#include <cstdint>
#include <cstdio>

namespace ts4ngx {

enum class Mode { DLAA, Quality, Balanced };
struct Size {
    UINT w=0, h=0, minW=0, minH=0, maxW=0, maxH=0;
};
struct Config {
    Mode mode=Mode::DLAA;
    UINT outW=0, outH=0;
    bool reversedZ=false;
    UINT inputW=0, inputH=0; // 0,0 selects the SDK recommendation
};
struct Frame {
    // All single-sampled, SRV-capable, input-sized, no HUD. Color is encoded [0,1].
    // Motion goes from the current to the previous input pixel and excludes jitter.
    ID3D11Texture2D *color=nullptr, *depth=nullptr, *motion=nullptr;
    // Shift of geometry in raster pixels. +X right, +Y down. Same jitter in depth and color.
    float jitterX=0, jitterY=0;
    bool reset=false;
};
struct Caps {
    int available=0, needsDriver=0, initResult=0;
    unsigned minDriverMajor=0, minDriverMinor=0;
};
class Backend {
public:
    Backend() = default;
    ~Backend();
    Backend(const Backend&)=delete;
    Backend& operator=(const Backend&)=delete;

    // One instance, one render-thread owner. Never call from DllMain.
    // dllDir must contain the release nvngx_dlss.dll. Both paths are existing absolute folders.
    bool init(ID3D11Device*, const wchar_t* dllDir, const wchar_t* writableDir);
    bool optimal(Mode, UINT outW, UINT outH, Size& input);
    bool create(const Config&);
    bool evaluate(ID3D11DeviceContext* immediate, const Frame&);
    // Borrowed references. Consume after successful evaluate(), before next evaluate()/create()/reset().
    ID3D11Texture2D* output() const;
    ID3D11ShaderResourceView* srv() const;
    const char* error() const { return last; }
    Caps caps() const { return capability; }
    Config current() const;
    std::uint64_t evaluations() const;
    void report(std::FILE*) const;
    // Waits for in-flight work only on teardown or mode change, once and bounded.
    // A repeated call after a timeout only polls. The destructor hands unfinished
    // or unreleased objects to a process-wide slot. Every init() retries it once
    // and refuses to start until it is empty. Failed releases are retried a fixed
    // number of times, after that the slot stays owned and DLSS stays off.
    bool reset();
    // The slot is occupied and a retry is still allowed. Start again soon.
    static bool pending();

private:
    struct State;
    State* p=nullptr;
    static inline State* unfinished=nullptr;
    Caps capability{};
    char last[256]{};
    bool fail(const char* operation, unsigned code=0);
    bool retire();
    bool failRelease(const char* operation, unsigned code);
};

} // namespace ts4ngx
