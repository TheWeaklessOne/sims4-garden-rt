#pragma once
#include "dxbc_container.h"

// Only the seven exact DXBCs captured in the main scene. The caller also
// checks the VS/PS pair and render target. No extra resources or constants.
struct TS4SurfacePatch {
private:
    using U = uint32_t;
    using Words = std::vector<U>;
    struct Plan {
        U bytes, layers, inject, light, fog;
    };
    static Plan plan(U ps) {
        // SHEX word offsets: sample/last albedo blend, lighting, fog output.
        switch (ps) {
            case 0x400b1740: return {1964,1,48,0,0};
            case 0xa89feb2d: return {3420,1,75,0,0};
            case 0x5d9d1c6a: return {1984,1,51,0,0};
            case 0xd4b7186c: return {3908,4,296,636,876}; // painted lot
            case 0x05408cc8: return {3684,2,228,800,822};
            case 0x544a4ffc: return {3960,3,277,869,891};
            case 0xe0f59ec3: return {4104,4,293,905,927};
            default: return {};
        }
    }
    static U bits(float f) { U u; memcpy(&u,&f,4); return u; }
    static constexpr U xyz = 0x00100072, w = 0x00100082, x = 0x00100012;
    static constexpr U rgb = 0x00100246, ww = 0x00100ff6, xx = 0x00100006;
    static constexpr U literal = 0x00004001;
    static void coarse(Words &o, U dst, U uv, U texture, U sampler) {
        // sample_b the original normalized UV with +1.35 mip bias.
        o.insert(o.end(),{0x8d00004a,0x800000c2,0x00155543,0x001000f2,dst,
            0x00101046,uv,0x00107e46,texture,0x00106000,sampler,literal,bits(1.35f)});
    }

    static void detail(Words &o, U tmp, U layers, bool lot) {
        const U buf = tmp+1;
        const bool grass = layers == 1;
        const U albedo = (grass || lot) ? 0 : 1;
        if (grass) {
            coarse(o,tmp,3,1,0);
            // Fade out near cutout edges in both footprints; leave r0.a intact.
            o.insert(o.end(),{
                0x07000033,w,tmp,ww,tmp,ww,0, // min
                0x09002032,w,tmp,ww,tmp,literal,bits(4.f),literal,bits(-2.f)
            });
        } else {
            // Reuse the game's normalized blend weights, in reverse layer order.
            // Neither the coarse alpha nor a coarser blend map affects coverage.
            for (U j=0; j<layers; ++j) {
                const U t = (lot ? 4 : 3)+j;
                const U s = t <= 5 ? t-1 : t; // s5 is the shadow sampler
                coarse(o,buf,lot ? 3 : 0,t,s);
                const U swizzle = xx + 0x550*(layers-1-j);
                if (!j) o.insert(o.end(),{0x07000038,xyz,tmp,rgb,buf,swizzle,lot ? 4u : 0u});
                else o.insert(o.end(),{0x09000032,xyz,tmp,rgb,buf,swizzle,lot ? 4u : 0u,rgb,tmp});
            }
        }
        // Luminance residual of the native albedo and its coarser footprint.
        // 0.12 * (saturate(0.5 + 4*residual) - 0.5) limits gain to +/-6%.
        o.insert(o.end(),{
            0x08000000,xyz,tmp,rgb,albedo,0x80100246,0x41,tmp,
            0x0a000010,x,tmp,rgb,tmp,0x4002,bits(.25f),bits(.5f),bits(.25f),0,
            0x09002032,x,tmp,xx,tmp,literal,bits(4.f),literal,bits(.5f),
            0x09000032,x,tmp,xx,tmp,literal,bits(.12f),literal,bits(-.06f)
        });
        if (grass) {
            // Only modify diffuse RGB. The original discard, lighting, fog,
            // alpha and optional specular term run verbatim afterwards.
            o.insert(o.end(),{
                0x07000038,x,tmp,xx,tmp,ww,tmp,
                0x09000032,xyz,0,rgb,0,xx,tmp,rgb,0
            });
        } else {
            // Keep the delta separate to preserve native luminance in o0.w.
            o.insert(o.end(),{0x07000038,xyz,tmp,rgb,albedo,xx,tmp});
        }
    }

public:
    static bool build(unsigned ps,const void *bytes,size_t size,std::vector<unsigned char>& output) {
        namespace dx = ts4skin::detail;
        const Plan p = plan(ps);
        if (!p.bytes || !bytes || size!=p.bytes) return false;
        U hash=2166136261u;
        auto raw=static_cast<const unsigned char*>(bytes);
        for (size_t j=0;j<size;++j) hash=(hash^raw[j])*16777619u;
        if (hash!=ps) return false;
        U digest[4];
        dx::checksum(raw,p.bytes,digest);
        if (memcmp(raw+4,digest,sizeof(digest))) return false;
        dx::Container c;
        if (!dx::parse(bytes,size,c)) return false;
        auto *code=dx::find(c,dx::fourcc("SHEX"));
        if (!code || code->data.size()<12 || code->data.size()%4) return false;
        Words t(code->data.size()/4);
        memcpy(t.data(),code->data.data(),code->data.size());
        if (t[0]!=0x50 || t[1]!=t.size()) return false;
        Words o={t[0],0};
        o.reserve(t.size()+160);
        const bool lot=ps==0xd4b7186c, grass=p.layers==1;
        U tmp=0;
        bool injected=false, lit=false, fogged=false, paint=false;
        for (U i=2,n=0; i<t.size(); i+=n) {
            n=(t[i]>>24)&127;
            if (!n || i+n>t.size()) return false;
            const U op=t[i]&2047;
            if (op==104) { // dcl_temps
                if (tmp || n!=2 || t[i+1]>32) return false;
                tmp=t[i+1];
                o.insert(o.end(),{t[i],tmp+2});
                continue;
            }
            if (i==p.fog) {
                if (!lit || n!=9 || op!=50 || t[i+1]!=0x00102072 || t[i+2]!=0) return false;
                // Redirect the original fogged RGB to a temporary. Add only
                // the attenuated diffuse delta. Preserve the specular term.
                o.insert(o.end(),{t[i],xyz,tmp+1});
                o.insert(o.end(),t.begin()+i+3,t.begin()+i+n);
                o.insert(o.end(),{
                    0x08000000,w,tmp,0x80100ff6,0x41,0,literal,bits(1.f),
                    0x09000032,0x00102072,0,rgb,tmp,ww,tmp,rgb,tmp+1
                });
                fogged=true;
                continue;
            }
            o.insert(o.end(),t.begin()+i,t.begin()+i+n);
            if (i==p.inject) {
                if (!tmp || (grass ? (op!=69 || n!=11) : (op!=50 || n!=9))) return false;
                detail(o,tmp,p.layers,lot);
                injected=true;
            }
            if (lot && i==335) { // attenuate by 1 - lot paint alpha
                if (!injected || n!=9 || op!=50) return false;
                o.insert(o.end(),{0x07000038,xyz,tmp,rgb,tmp,ww,0});
                paint=true;
            }
            if (i==p.light) {
                if (!injected || (lot ? (n!=7 || op!=56 || !paint) : (n!=9 || op!=50))) return false;
                // The second source is the native diffuse illumination,
                // including SSAO and lightmaps. No specular or sky boost.
                o.insert(o.end(),{0x07000038,xyz,tmp,rgb,tmp,t[i+5],t[i+6]});
                lit=true;
            }
        }
        if (!injected || (!grass && !fogged)) return false;
        o[1]=static_cast<U>(o.size());
        code->data.resize(o.size()*4);
        memcpy(code->data.data(),o.data(),code->data.size());
        output=dx::build(c);
        return true;
    }
};
