/*
DXBC container helpers adapted from TheWeaklessOne/ac-unity-dlss
src/dxbc_patch.h at 29ef6b87eb70b3f55c7e987225a2ec9d534f17ca.
MIT License

Copyright (c) 2026 TheWeaklessOne

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
#pragma once
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace ts4skin { namespace detail {
using u8 = uint8_t; using u32 = uint32_t;

constexpr u32 fourcc(const char *s) { return (u32)(u8)s[0] | ((u32)(u8)s[1] << 8) | ((u32)(u8)s[2] << 16) | ((u32)(u8)s[3] << 24); }
struct Chunk { u32 id; std::vector<u8> data; };
struct Container { std::vector<Chunk> chunks; };

inline bool parse(const void *code, size_t size, Container &c) {
	const u8 *p = static_cast<const u8 *>(code);
	if (!code || size > (1u << 20) || size < 32 || memcmp(p, "DXBC", 4) != 0) return false;
	u32 n; memcpy(&n, p + 28, 4);
	if (32 + 4ull * n > size) return false;
	for (u32 i = 0; i < n; ++i) {
		u32 off; memcpy(&off, p + 32 + 4 * i, 4);
		if (off + 8ull > size) return false;
		u32 id, len; memcpy(&id, p + off, 4); memcpy(&len, p + off + 4, 4);
		if (off + 8ull + len > size) return false;
		Chunk ch{id, std::vector<u8>(p + off + 8, p + off + 8 + len)};
		c.chunks.push_back(std::move(ch));
	}
	return true;
}
inline Chunk *find(Container &c, u32 id) { for (Chunk &ch : c.chunks) if (ch.id == id) return &ch; return nullptr; }

// DXBC checksum: MD5 over everything after the hash with a non-standard final block.
inline u32 rol(u32 x, u32 c) { return (x << c) | (x >> (32 - c)); }
inline void md5_block(u32 s[4], const u32 x[16]) {
	static const u32 K[64] = {
		0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
		0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
		0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
		0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
	static const u32 R[64] = {7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21};
	u32 a = s[0], b = s[1], c = s[2], d = s[3];
	for (u32 i = 0; i < 64; ++i) {
		u32 f, g;
		if (i < 16) { f = (b & c) | (~b & d); g = i; }
		else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
		else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
		else { f = c ^ (b | ~d); g = (7 * i) & 15; }
		const u32 t = d; d = c; c = b;
		b = b + rol(a + f + K[i] + x[g], R[i]);
		a = t;
	}
	s[0] += a; s[1] += b; s[2] += c; s[3] += d;
}
inline void checksum(const u8 *blob, u32 size, u32 out[4]) {
	const u8 *p = blob + 20; u32 n = size - 20;
	u32 s[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
	u32 x[16];
	u32 left = n;
	while (left >= 64) { memcpy(x, p, 64); md5_block(s, x); p += 64; left -= 64; }
	const u32 bits = n * 8, bits2 = (bits >> 2) | 1;
	u8 b[64] = {};
	if (left < 56) {
		memcpy(b, &bits, 4); memcpy(b + 4, p, left); b[4 + left] = 0x80;
		memcpy(b + 60, &bits2, 4);
		memcpy(x, b, 64); md5_block(s, x);
	} else {
		memcpy(b, p, left); b[left] = 0x80;
		memcpy(x, b, 64); md5_block(s, x);
		memset(b, 0, 64);
		memcpy(b, &bits, 4); memcpy(b + 60, &bits2, 4);
		memcpy(x, b, 64); md5_block(s, x);
	}
	memcpy(out, s, 16);
}
inline std::vector<u8> build(const Container &c) {
	u32 total = 32 + 4 * (u32)c.chunks.size();
	for (const Chunk &ch : c.chunks) total += 8 + (u32)ch.data.size();
	std::vector<u8> o(total, 0);
	memcpy(o.data(), "DXBC", 4);
	const u32 ver = 1, cnt = (u32)c.chunks.size();
	memcpy(&o[20], &ver, 4); memcpy(&o[24], &total, 4); memcpy(&o[28], &cnt, 4);
	u32 pos = 32 + 4 * cnt;
	for (u32 i = 0; i < cnt; ++i) {
		memcpy(&o[32 + 4 * i], &pos, 4);
		const Chunk &ch = c.chunks[i];
		const u32 len = (u32)ch.data.size();
		memcpy(&o[pos], &ch.id, 4); memcpy(&o[pos + 4], &len, 4);
		if (len) memcpy(&o[pos + 8], ch.data.data(), len);
		pos += 8 + len;
	}
	u32 h[4]; checksum(o.data(), total, h);
	memcpy(&o[4], h, 16);
	return o;
}

struct SigElem { const char *name; u32 index, sysval, comptype, reg, mask_rw; };
// Appends elements to an ISGN/OSGN chunk.
inline void sig_append(Chunk &ch, const std::vector<SigElem> &add) {
	u32 count, eight; memcpy(&count, ch.data.data(), 4); memcpy(&eight, ch.data.data() + 4, 4);
	const u32 hdr = 8, old_el = 24 * count, delta = 24 * (u32)add.size();
	std::vector<u8> strings(ch.data.begin() + hdr + old_el, ch.data.end());
	std::vector<u8> out(hdr + old_el + delta, 0);
	const u32 nc = count + (u32)add.size();
	memcpy(out.data(), &nc, 4); memcpy(out.data() + 4, &eight, 4);
	memcpy(out.data() + hdr, ch.data.data() + hdr, old_el);
	for (u32 i = 0; i < count; ++i) { u32 no; memcpy(&no, &out[hdr + 24 * i], 4); no += delta; memcpy(&out[hdr + 24 * i], &no, 4); }
	out.insert(out.end(), strings.begin(), strings.end());
	for (size_t i = 0; i < add.size(); ++i) {
		const u32 no = (u32)out.size();
		out.insert(out.end(), add[i].name, add[i].name + strlen(add[i].name) + 1);
		const u32 e[6] = {no, add[i].index, add[i].sysval, add[i].comptype, add[i].reg, add[i].mask_rw};
		memcpy(&out[hdr + old_el + 24 * i], e, 24);
	}
	while (out.size() % 4) out.push_back(0xAB);
	ch.data = std::move(out);
}

}} // ts4skin::detail
