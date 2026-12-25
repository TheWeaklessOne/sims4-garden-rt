#pragma once
#include "../frame/dxbc_container.h"

// DX11 vs_5_0. Only the SV_Position writes are redirected. This keeps
// shadow-space calculations and the water reflection projection untouched.
namespace ts4jitter {
inline bool patch(const void* bytes, size_t size, std::vector<unsigned char>& output, unsigned cb = 13,
                  bool* camera = nullptr) {
    namespace dx = ts4skin::detail;
    using U = uint32_t;
    if (!bytes || size < 40 || size > (1u << 20) || cb >= 14) return false;
    const auto* raw = static_cast<const unsigned char*>(bytes);
    U total = 0, digest[4];
    memcpy(&total, raw + 24, 4);
    if (total != size) return false;
    dx::checksum(raw, total, digest);
    if (memcmp(raw + 4, digest, 16)) return false;
    dx::Container container;
    if (!dx::parse(bytes, size, container)) return false;
    auto* blob = dx::find(container, dx::fourcc("SHEX"));
    auto* sig = dx::find(container, dx::fourcc("OSGN"));
    if (!blob || !sig || blob->data.size() % 4 || blob->data.size() < 12 || sig->data.size() < 8) return false;
    std::vector<U> code(blob->data.size() / 4);
    memcpy(code.data(), blob->data.data(), blob->data.size());
    if (code[0] != 0x10050 || code[1] != code.size() || code.back() != 0x0100003e) return false;
    U pos = ~0u;
    U records = 0;
    memcpy(&records, sig->data.data(), 4);
    if (!records || records > 32 || sig->data.size() < size_t(8 + records*24)) return false;
    for (U i=0; i<records; ++i) {
        U o[6]; memcpy(o, sig->data.data() + 8 + 24*i, 24);
        if (o[2] == 1) { // D3D_NAME_POSITION
            if (pos != ~0u || o[3] != 3 || o[4] >= 32 || (o[5]&15u) != 15u) return false;
            pos = o[4];
        }
    }
    if (pos == ~0u) return false;
    bool positionDeclared = false;
    U body = 0, temp = 0, tempIndex = 0, cbIndex = 0, mask = 0;
    for (U i = 2; i < code.size();) {
        const U op = code[i] & 0x7ffu;
        U len = (code[i] >> 24) & 127u;
        if (op == 53) { // CUSTOMDATA / immediate constants
            if (i+1 >= code.size() || code[i+1] < 2) return false;
            len = code[i+1];
        }
        if (!len || i+len > code.size()) return false;
        if (op == 53 || (op >= 88 && op <= 106)) {
            if (body) return false;
            if (op == 89) {
                if (len != 4 || code[i+2] == cb) return false;
                if (!cbIndex) cbIndex = i;
                if (camera && code[i+2] == 2) *camera = true; // b2, view constants
            } else if (op == 103 && len == 4 && code[i+3] == 1) {
                if (positionDeclared || code[i+1] != 0x001020f2u || code[i+2] != pos) return false;
                positionDeclared = true;
            } else if (op == 104) {
                if (len != 2 || tempIndex || code[i+1] >= 4096) return false;
                tempIndex = i + 1;
                temp = code[tempIndex]++;
            }
        } else if (op == 62) {
            if (len != 1 || i + 1 != code.size()) return false;
        } else {
            // The archive uses straight-line VS code. Unsupported control
            // flow, extension instructions and indirect outputs fail closed.
            if (i+1 >= code.size() || !positionDeclared) return false;
            switch(op) {
                case 0: case 1: case 14: case 15: case 16: case 17:
                case 25: case 26: case 27: case 29: case 30: case 35:
                case 38: case 43: case 47: case 49: case 50: case 51:
                case 52: case 54: case 55: case 56: case 57: case 64:
                case 65: case 67: case 68: case 75: case 77: case 86:
                    break;
                default: return false;
            }
            if (!body) body = i;
            if (((code[i+1] >> 12) & 255u) == 2u) {
                if (len < 3 || (code[i+1] & ~0xf0u) != 0x00102002u) return false;
                if (code[i+2] == pos) {
                    mask |= code[i+1] & 0xf0u;
                    code[i+1] &= ~0x2000u; // oPos.mask -> rTemp.mask
                    code[i+2] = temp;
                }
            }
        }
        i += len;
    }
    if (!body || mask != 0xf0 || !positionDeclared) return false;
    if (!tempIndex) code.insert(code.begin()+body, {0x02000068u, 1u});
    if (!cbIndex) cbIndex = 2 + ((code[2] & 0x7ffu) == 106u);
    code.insert(code.begin()+cbIndex, {0x04000059u, 0x00208e46u, cb, 1u});
    code.insert(code.end()-1, {
        // mad oPos.xy, rTemp.wwww, cbN[0].xyxx, rTemp.xyxx
        0x0a000032u, 0x00102032u, pos, 0x00100ff6u, temp, 0x00208046u, cb, 0u, 0x00100046u, temp,
        // mov oPos.zw, rTemp.xyzw
        0x05000036u, 0x001020c2u, pos, 0x00100e46u, temp
    });
    code[1] = static_cast<U>(code.size());
    blob->data.resize(code.size()*4);
    memcpy(blob->data.data(), code.data(), blob->data.size());
    output = dx::build(container);
    return true;
}
} // namespace ts4jitter
