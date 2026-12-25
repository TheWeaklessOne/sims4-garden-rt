#pragma once

// The game draws its whole interface with Scaleform. Those vertex shaders keep
// their reflection data, the shaders of the world are shipped without it.
// Every Scaleform vertex shader reads one constant buffer made of a flat 2D
// transform, so it cannot use the world camera. Recognition by content covers
// all variants in the game file, including ones never seen in a recording.
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ts4screen::detail {

inline bool scaleformVertex(const void* code, size_t size) {
    struct Bytes {
        const uint8_t* data; size_t size;
        bool word(size_t at, uint32_t& v) const {
            if (at > size || size - at < 4) return false;
            std::memcpy(&v, data + at, 4);
            return true;
        }
        bool is(size_t at, const char* name) const {
            const size_t n = std::strlen(name) + 1;
            return at <= size && size - at >= n && !std::memcmp(data + at, name, n);
        }
    };
    const Bytes file{static_cast<const uint8_t*>(code), size};
    uint32_t magic = 0, chunks = 0;
    if (!code || !file.word(0, magic) || magic != 0x43425844 || !file.word(28, chunks) || chunks > 32)
        return false;
    for (uint32_t i = 0; i < chunks; ++i) {
        uint32_t at = 0, tag = 0, length = 0;
        if (!file.word(32 + 4*size_t(i), at) || !file.word(at, tag) || !file.word(size_t(at)+4, length)) return false;
        if (tag != 0x46454452) continue; // RDEF
        if (size - at - 8 < length) return false;
        const Bytes info{file.data + at + 8, length};
        uint32_t buffers = 0, buffer = 0, bindings = 0, version = 0, variables = 0, variable = 0;
        if (!info.word(0, buffers) || !info.word(4, buffer) || !info.word(8, bindings) || !info.word(16, version) ||
            buffers != 1 || bindings != 1 || version >> 16 != 0xfffe ||
            !info.word(size_t(buffer)+4, variables) || !info.word(size_t(buffer)+8, variable) ||
            !variables || variables > 8) return false;
        const size_t stride = (version >> 8 & 0xff) >= 5 ? 40 : 24;
        bool transform = false;
        for (uint32_t k = 0; k < variables; ++k) {
            uint32_t name = 0;
            if (!info.word(variable + stride*k, name)) return false;
            const bool matrix = info.is(name, "mvp") || info.is(name, "vfuniforms");
            if (!matrix && !info.is(name, "texgen") && !info.is(name, "cxmul") && !info.is(name, "cxadd"))
                return false;
            transform |= matrix;
        }
        return transform;
    }
    return false;
}

// Filled while shaders are created, read by every draw on worker threads.
class HashSet {
    static constexpr uint32_t slots = 2048;
    std::array<std::atomic<uint32_t>,slots> slot_{};
    std::atomic<uint32_t> size_ = 0;
public:
    bool add(uint32_t hash) {
        if (!hash) return false;
        for (uint32_t i = 0; i < slots; ++i) {
            uint32_t old = 0;
            auto& slot = slot_[(hash + i) % slots];
            if (slot.compare_exchange_strong(old, hash)) { ++size_; return true; }
            if (old == hash) return true;
        }
        return false;
    }
    bool has(uint32_t hash) const {
        if (!hash) return false;
        for (uint32_t i = 0; i < slots; ++i) {
            const auto value = slot_[(hash + i) % slots].load(std::memory_order_relaxed);
            if (value == hash) return true;
            if (!value) return false;
        }
        return false;
    }
    uint32_t size() const { return size_; }
};

} // namespace ts4screen::detail
