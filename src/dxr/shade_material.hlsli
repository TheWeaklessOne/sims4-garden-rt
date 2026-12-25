// Camera-relative W is checked against the *current* raster depth before
// either target of the material replay can influence the ray or its resolve.
Texture2D<float4> nativeTex : register(t6);
static const uint glassKind = 10u; // screen layer only, never an opaque BLAS face

float2 octWrap(float2 v) {
    return (1.f-abs(v.yx))*float2(v.x<0 ? -1.f : 1.f,v.y<0 ? -1.f : 1.f);
}
float2 packNormal(float3 n) {
    float2 xy=n.xy/max(1.e-6f,dot(abs(n),1.f.xxx));
    if (n.z<0) xy=octWrap(xy);
    return xy;
}
float3 unpackNormal(float2 xy) {
    float3 n=float3(xy,1.f-abs(xy.x)-abs(xy.y));
    if (n.z<0) n.xy=octWrap(n.xy);
    return normalize(n);
}

// An opt-in screen/emission or cut-surface marker. BLAS kind 6 by itself
// means a moving character, and cannot activate this protection.
bool nativeOnly(uint2 pixel,float w,out float2 marker) {
    marker=0;
    if ((hasMaterial&1u)==0 || w<=0) return false;
    float4 m=materialTex[pixel];
    uint packed=(uint(round(m.w*255.f))<<8u)|uint(round(m.z*255.f));
    if ((packed>>13u)!=6u) return false;
    float stored=exp2(float(packed&8191u)/512.f-6.f);
    float delta=abs(w-stored);
    // WallTopBottom can apply +0.0001 in clip space before division.
    if (m.g==0.f && abs(B)>.001f) delta=min(delta,abs(w*(1.f+.0001f/B)-stored));
    if (delta>max(.002f,w*.0017f)) return false;
    marker=m.rg;
    return true;
}

bool readMaterial(uint2 pixel,float w,uint kind,out float amplitude,out float gloss,out float sun) {
    amplitude=0;gloss=.4f;sun=-1;
    if ((hasMaterial&1u)==0 || kind==6 || kind>7 || !kind || w<=0) return false;
    float4 m=materialTex[pixel];
    uint packed=(uint(round(m.w*255.f))<<8u)|uint(round(m.z*255.f));
    float checkW=exp2(float(packed&8191u)/512.f-6.f);
    if ((packed>>13u)!=kind || abs(w-checkW)>max(.002f,w*.0017f)) return false;
    amplitude=m.x;
    gloss=m.y;
    if ((hasMaterial&2u)!=0) {
        uint code=uint(round(m.y*255.f));
        gloss=float(code&15u)/15.f;
        if ((code>>4u)<15u) sun=float(code>>4u)/14.f;
    }
    // Only the confirmed rain-terrain replay marks a water receiver.
    // Ordinary terrain can still supply PCF but never a specular response.
    if (kind==5 && ((hasMaterial&2u)==0 || gloss<.999f)) amplitude=0;
    return true;
}

struct NativeLight {
    float3 normal;     // shading normal in world space
    float sun;         // fraction of diffuse illumination from the current sun
    float visibility;  // stock SSAO multiplier
};

NativeLight nativeLight(uint2 pixel,bool valid,float3 ng,float3 viewRay) {
    NativeLight result={ng,-1.f,1.f};
    if (!valid || (hasMaterial&4u)==0) return result;
    float4 encoded=nativeTex[pixel];
    if (all(encoded.rg==0)) return result;
    float3 ns=unpackNormal(encoded.rg*2.f-1.f);
    // Geometry is two-sided. Refuse an inconsistent normal and never launch a
    // tangent-space perturbed reflection back into the geometric surface.
    float alignment=dot(ng,ns);
    if (alignment<0) ns=-ns;
    if (abs(alignment)>.55f && dot(viewRay,ns)<-.015f && dot(reflect(viewRay,ns),ng)>.005f)
        result.normal=ns;
    result.sun=encoded.b;
    result.visibility=encoded.a;
    return result;
}

// m.r stores sqrt(environment gain after specular.rgb, overlay and decals).
// Dirt is already in this one number; never attenuate a second time at resolve.
// Keep the observed weak floor/wall baseline (0.034..0.040 in Kitchen) matte.
// A missing measurement, a zero-valued map or a fully covered pixel stays dry,
// including at grazing angles. A table or refrigerator gets no class minimum.
float surfaceGain(uint kind,float rootGain,bool valid) {
    if (!valid) return 0.f;
    float power=rootGain*rootGain;
    if (kind==1 || kind==7) return power*smoothstep(.042f,.10f,power);
    if (kind==2) return power*smoothstep(.066f,.15f,power);
    if (kind==3 || kind==4) return power;
    // Terrain is grass, sand and soil. Its puddles are wet ground, not a pool.
    if (kind==5) return .25f*power;
    return 0.f;
}

// The original Phong lobe reaches half maximum at cos(theta)=k/(1+k).
// Its tangent-plane half-width is approximated by sqrt(2/(1+k)). Where
// a surface has only a cube selector we use it as a bounded width proxy.
float lobeWidth(uint kind,float gloss) {
    if (kind==glassKind) return .012f;
    if (kind==5u) return .12f;
    if (kind==3 || kind==4 || kind==7) return sqrt(2.f/(21.f+380.f*gloss));
    return lerp(.28f,.045f,gloss);
}

// Finite width of the reflected image. Floor and wall maps only name a cube
// channel: all wood floors of the archive store 1 there, so that selector
// cannot separate varnish from satin wood. Both classes get one satin lobe.
// lobeWidth above still drives the angular response, energy is unchanged.
static const float floorImageWidth=.05f;
float imageWidth(uint kind,float gloss) {
    return (kind==1u || kind==2u) ? floorImageWidth : lobeWidth(kind,gloss);
}
// Receiver-side share of that width. Glass, chrome and glazed ceramics keep
// the direct ray. Rough Phong classes take the whole lobe.
float receiverWidth(uint kind,float gloss) {
    if (kind==glassKind) return 0.f;
    if (kind==1u || kind==2u) return floorImageWidth;
    float spread=imageWidth(kind,gloss);
    return spread*smoothstep(.055f,.12f,spread);
}

// The stock frame of a prop already has its cube reflection, which cannot be
// separated from the diffuse color. On dark rough plastic a second full lobe
// reads as a glowing plate. Bound the added light by the light of the surface
// itself. Smooth classes, floors and walls are not touched.
float3 boundRough(float3 delta,float3 direct,uint kind,float gloss) {
    if (kind!=3u && kind!=4u) return delta;
    const float3 luma=float3(.2126f,.7152f,.0722f);
    float added=dot(delta,luma);
    float rough=smoothstep(.09f,.15f,lobeWidth(kind,gloss));
    if (added<=0.f || rough<=0.f) return delta;
    float limit=.35f*dot(direct,luma)+.0015f;
    return delta*lerp(1.f,limit*(1.f-exp(-added/limit))/added,rough);
}

// The game builds bottles, taps and handles from a few flat strips. Each strip
// has one direction, so a lit wall behind a dark bottle fills whole strips at
// its outline. Bound the added light of a narrow strip by the light it already
// shows. Bright chrome keeps its image. Table tops and doors have wide faces.
float slimFacet(float3 a,float3 b,float3 c) {
    float3 ab=b-a,ac=c-a,bc=c-b;
    float side=sqrt(max(dot(bc,bc),max(dot(ab,ab),dot(ac,ac))));
    return 1.f-smoothstep(.05f,.10f,length(cross(ab,ac))/max(side,1.e-5f));
}
float boundSlim(float support,float response,float3 color,float3 direct,float slim) {
    const float3 luma=float3(.2126f,.7152f,.0722f);
    float strength=min(response*support,.75f);
    float added=strength*dot(color-direct,luma),limit=.6f*dot(direct,luma)+.01f;
    if (added<=limit) return support;
    return lerp(support,strength*limit/(added*response),slim);
}

// The share of its own light a wet surface can lose to a reflection. Water over
// stone takes away what it mirrors by Fresnel's law and nothing more. Without
// this bound a dark bush leaves black stains on a light pavement.
// The floors of a lot share their class with dry rooms. Only the gain of a
// puddle tells that they are wet.
float puddleShare(uint kind,float gain) {
    return kind==1u || kind==7u ? smoothstep(.25f,.35f,gain) : 0.f;
}
float3 boundWet(float3 delta,float3 direct,uint kind,float gain,float incidence) {
    float wet=kind==7u || kind==5u ? 1.f : puddleShare(kind,gain);
    [branch] if (wet<=0.f) return delta;
    float edge=1.f-saturate(incidence);
    float edge2=edge*edge;
    return lerp(delta,max(delta,-(.0204f+.9796f*edge2*edge2*edge)*direct),wet);
}

// Water runs off a vertical face, only a damp film stays on it.
float drainedGain(uint kind,float gain,float3 n) {
    return abs(n.y)<.5f ? lerp(gain,.07f,puddleShare(kind,gain)) : gain;
}

float fresnelWeight(uint kind,float incidence,float gain,float spread) {
    float edge=1.f-saturate(incidence);
    float edge2=edge*edge;
    float fifth=edge2*edge2*edge;
    if (kind==glassKind)
        return reflectStrength*gain*(.04f+.96f*fifth);
    if (kind==5u)
        // Wet Terrain reports puddle coverage, not F0. Water/air at normal
        // incidence reflects ((1.333-1)/(1.333+1))^2 of incident radiance.
        return reflectStrength*gain*(.0204f+.9796f*fifth);
    // The map measures an environment response, not an index of refraction.
    // A Schlick-shaped directional increase is bounded for a broad lobe. Keep
    // the measured amplitude as the normal-incidence response (no additive F0).
    float directionality=1.f/(1.f+16.f*spread*spread);
    // Without a ceiling the ground under a sign glows like the sign. A puddle
    // gives back .30 from above, .36 where people usually look at it and .40 of
    // the sign at most, until the view is so flat that damp stone does as well.
    // The strength only grows from the film to the puddle, so its rim has no
    // line. Polished floors of dry rooms stay below their ceiling.
    if (kind==1u) gain=min(gain,.30f);
    float weight=gain*(1.f+3.f*directionality*fifth);
    if (kind==7u) weight=min(weight,min(.3f+.9f*fifth,max(.4f,.2f+.45f*fifth)));
    return reflectStrength*weight;
}

// RGB of the filtered ray remains premultiplied by its confidence. Only here
// does the exact full-resolution receiver strength enter the final product.
// Negative planeMap.z encodes the share of confidence borrowed from the
// spatial pre-clip estimate. Limit its contribution at the actual receiver.
float4 boundCoarse(float4 ray,float marker,float response) {
    if (marker>=0 || ray.a<=0) return ray;
    // The sample already contains both colors. Cap the *fraction* of the
    // spatial donor even if it is white and the aged probe is black.
    // Both are scaled together to preserve the measured hue.
    return ray*min(1.f,.12f/max(1.e-6f,-marker*response));
}

float4 applyReceiver(float4 ray,float response) {
    if (ray.a<0.f || response<=0.f) return 0;
    return ray*min(max(0.f,response),.75f/max(ray.a,1.e-6f));
}

// Use a normal, finite half as a bit container. Classes 1..10 occupy
// bits 11..14, the lobe selector bits 8..10. Native receivers store the
// *geometric* AO and directional occlusion (4 bits each). They are filtered
// before applying the destination pixel's exact SSAO and direct-light share.
// Unmeasured surfaces carry amplitude affinity and a conservative PCF gate.
float metaCode(uint kind,float gloss,float rootGain,float pcf,bool native,float occ,float shadow) {
    uint code=(kind<<11)|(uint(round(saturate(gloss)*7.f))<<8);
    if (native) {
        code|=0x8000u|(uint(round(saturate(occ)*15.f))<<4)|uint(round(saturate(shadow)*15.f));
    } else {
        code|=(uint(round(saturate(rootGain)*15.f))<<4)|(pcf<0 ? 15u : uint(round(saturate(pcf)*14.f)));
    }
    return f16tof32(code);
}
uint metaKind(float code) {return (f32tof16(code)>>11)&15u;}
float metaGloss(float code) {return float((f32tof16(code)>>8)&7u)/7.f;}
float metaRoot(float code) {return float((f32tof16(code)>>4)&15u)/15.f;}
float2 metaOcclusion(float code) {
    uint bits=f32tof16(code);
    return float2((bits>>4)&15u,bits&15u)*(1.f/15.f);
}
float lightAffinity(float code,float pcf,bool native) {
    if ((code<0)!=native) return 0.f;
    if (native) return 1.f;
    uint light=f32tof16(code)&15u;
    if (pcf<0) return light==15u?1.f:0.f;
    if (light==15u || (pcf==0 && light!=0u)) return 0.f;
    return 1.f-smoothstep(.04f,.17f,abs(pcf-float(light)/14.f));
}

float missingOcclusion(float occ,float stockVisibility,float sunFraction) {
    // Limit the *combined* ambient visibility to min(stock,ray). The input
    // color already contains stock; multiplying it again double-darkens corners.
    float target=1.f-saturate(aoStrength*occ);
    float missing=max(0.f,1.f-target/max(.001f,stockVisibility));
    return missing*(1.f-saturate(sunFraction));
}

uint motionClass(uint kind,float3 n) {
    float3 size=abs(n);
    uint axis=(size.x>=size.y && size.x>=size.z)?0u:(size.y>=size.z?1u:2u);
    return size[axis]>=.995f ? kind+16u*(2u*axis+(n[axis]<0?1u:0u)) : 0u;
}
