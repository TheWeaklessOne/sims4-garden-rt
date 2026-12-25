// Hardware geometry drives visibility. Display-domain incident colors are
// estimated from depth-confirmed samples and expire on scene changes.
RaytracingAccelerationStructure scene : register(t0);
StructuredBuffer<float3> vertices : register(t1);
Texture2D<float4> original : register(t2);
Texture2D<float> depthTex : register(t3);
StructuredBuffer<uint> tags : register(t4);
Texture2D<float4> materialTex : register(t5);
StructuredBuffer<uint> retainProbe : register(t9);
RWTexture2D<float4> outputTex : register(u0);
RWTexture2D<float4> effectMap : register(u1);    // linear lighting delta + packed receiver metadata
RWTexture2D<float4> planeMap : register(u2);     // oct WS normal, virtual W or -coarse support, camera W (<0 water)
RWTexture2D<float4> specMap : register(u4);      // incident color times confidence, and confidence
RWTexture2D<float4> lobeMap : register(u7);      // the same after the finite lobe, -1 without a receiver
struct Probe {float3 rgb; uint stamp;};
struct Face {
    float3 normal; uint kind;
    Probe center, a, b, c;
};
RWStructuredBuffer<Face> faces : register(u3);

cbuffer Parameters : register(b0)
{
    float3 eye; float A;
    float3 projectionX; float B;
    float3 projectionY; float bias;
    float3 projectionW; float relTol;
    float3 inverseX; float radius;
    float3 inverseY; float aoStrength;
    float3 inverseZ; float reflectionDistance;
    uint width; uint height; uint stepSize; uint faceCount;
    uint frameNumber; uint refresh; uint effects; uint inspection;
    uint samples; uint history; uint reflectMask; uint hasMaterial;
    float reflectStrength; float indirectDistance; float indirectStrength; float sunStrength;
    float2 jitter; float sunDistance; uint sunSamples;
    float3 toSun; float sunAngle;
    float sunSoftening; float sunBounce; float glow;
}

#define debug inspection
// composeLive runs in the game with debug 0 and step 2. It sets both to
// constants, so the compiler drops every diagnostic branch. All other entry
// points take the values of the host.
static uint activeInspection=inspection;
static uint activeStep=stepSize;
static bool liveWindow=false;
#undef inspection
#undef stepSize
#define inspection activeInspection
#define stepSize activeStep
#define staticCount (reflectMask>>12)
// The input contract is display-referred LDR. An FP16 surface may still carry
// Inf, NaN or an unresolved highlight, and one such texel would stay in the
// face memory. saturate returns 0 for NaN and is exact for every UNORM code.
float3 incoming(float3 color) { color=saturate(color); return color*color; }

float cameraW(float rawZ) {
    // A + B/W on TS4 perspective cameras. Reject clear depth before reconstruction.
    if (!(rawZ > 0.f && rawZ < 1.f)) return -1.f;
    float w = B / (rawZ-A);
    return w > 0.001f && w < 1.e4f ? w : -1.f;
}

float3 rayVector(uint2 p) {
    float2 uv = (float2(p)+.5f-jitter) * (1.f/float2(width,height));
    float3 q = float3(uv*float2(2,-2) + float2(-1,1), 1);
    return float3(dot(inverseX,q),dot(inverseY,q),dot(inverseZ,q));
}

#include "shade_material.hlsli"
#include "../glass/surface.hlsli"
#include "../hydro/layer.hlsli"
#include "../reflection_motion/witness.hlsli"
#include "../reflection_motion/contrast/detail_axis.hlsli"

bool layerCovers(uint2 p,float w) {
    if (hydroCovered(p,w)) return true;
    if ((hasMaterial&16u)==0) return false;
    float paneW,amount;
    return glassInFront(p,w,paneW,amount);
}

bool observed(float3 pos, out float3 color, float3 planeNormal=0.f, uint planeKind=0u) {
    color=0;
    float3 v=pos-eye;
    float w=dot(v,projectionW);
    if (w<=.01f) return false;
    float2 uv=float2(dot(v,projectionX),dot(v,projectionY)) / w * float2(.5f,-.5f) + .5f;
    float2 pix=uv*float2(width,height)+jitter;
    if (any(pix<0.f) || any(pix>=float2(width,height))) return false;
    uint2 p=uint2(pix);
    float z=cameraW(depthTex[p]);
    if (abs(z-w)>max(.004f, w*relTol) || layerCovers(p,z)) return false;
    // Depth tolerance alone can accept a window frame 20 mm in front of
    // the sampled wall. Compare with this triangle's own plane, allowing
    // the half-pixel support of the raster sample, even on a steep slope.
    // A sample behind the plane belongs to another object as well. Only the
    // tagged walls have a VS that moves clip Z away by a known amount.
    float3 sampleRay=rayVector(p);
    float ahead=dot(v-sampleRay*z,planeNormal);
    if (dot(v,planeNormal)<0.f) ahead=-ahead;
    float slack=max(.0015f,.0002f*w);
    [branch] if (abs(ahead)>slack && w<32.f && (ahead>0.f || planeKind!=0u)) {
        // rayVector is analytic, so adjacent locations also work at borders.
        float3 dx=rayVector(p+uint2(1,0))-sampleRay;
        float3 dy=rayVector(p+uint2(0,1))-sampleRay;
        float footprint=.5f*z*(abs(dot(dx,planeNormal))+abs(dot(dy,planeNormal)));
        float gap=abs(ahead);
        if (ahead<0.f && planeKind==2u && B<-.005f)
            gap=min(gap,abs(ahead-z*(.0001f/B)*abs(dot(sampleRay,planeNormal))));
        if ((gap-footprint)*(1.f-smoothstep(24.f,32.f,w))>slack) return false;
    }
    color=incoming(original[p].rgb);
    return true;
}

// Measured probe: low 16 bits are a modular effective timestamp, then a
// 5-bit spatial disagreement and 3-bit aging rate. The high byte of the
// center still carries re-entry loss. Pin obsolete ages at 4095 (>3600).
// A skipped interval longer than history also resets the host-side epoch.
uint centerAge(uint stamp,uint now) { return (now-stamp)&0xffffu; }
float returnLoss(uint stamp,float marker) {
    return marker<=-2.f ? 0.f : float(stamp>>24u)*(1.f/255.f);
}
// The high byte of the first corner carries what the memory of the triangle
// still lacks. One visible point gives its color to the whole triangle, also to
// the part beyond the border, which a mirror may show long before. Blend it in.
static const uint memoryStep=16u; // of 255 per frame, about a quarter of a second
float memoryTrust(Face f) {return 1.f-float(f.a.stamp>>24u)*(1.f/255.f);}
float probePersistence(uint age,uint span) {
    // Hide a static surface during a short orbit without changing its
    // confidence a second time on re-entry. Keep the hard expiry intact.
    float fade=smoothstep(0.f,float(max(1u,span)),float(age));
    // Reserve two codes for a direct observation. A short plateau avoids
    // independent FP16 rounding of premultiplied RGB and transmittance.
    return 1.f-max(age==0u?0.f:1.f/128.f,fade*fade);
}
float probeSupport(uint age,uint span) {
    return probePersistence(age,span);
}

float visibleDifference(float3 a,float3 b) {
    float3 d=abs(sqrt(max(0.f,a))-sqrt(max(0.f,b)));
    return max(d.x,max(d.y,d.z));
}
struct Fresh {float3 sum; uint count; float change;};
void refreshProbe(inout Probe p,float3 position,float3 normal,uint kind,inout bool seen,inout Fresh fresh) {
    float3 sampleColor;
    if (observed(position,sampleColor,normal,kind)) {
        uint streak=0u;
        const uint age=centerAge(p.stamp,frameNumber);
        if (p.rgb.x>=0.f && age<=12u) {
            float change=visibleDifference(p.rgb,sampleColor);
            fresh.change=max(fresh.change,change);
            // Each of the eight DLAA phases can put another texel under the
            // point, such as the edge of a sun stripe. One flash would color
            // every hidden point of the triangle, so average over the cycle.
            // A first or long hidden sample still counts in full.
            // The average lies between the phases, so a still picture gives
            // both signs within one cycle. Eight equal signs in a row are a
            // new lamp or new dirt. Take that color without a trail.
            if (change>1.f/256.f) {
                const uint side=dot(sampleColor-p.rgb,float3(.5f,.3f,.2f))<0.f?16u:0u;
                const uint last=(p.stamp>>16)&31u;
                streak=side|(age==1u && (last&16u)==side?min(last&15u,7u)+1u:1u);
                if ((streak&15u)>=8u) streak=0u;
                else sampleColor=lerp(p.rgb,sampleColor,1.f/8.f);
            }
        }
        fresh.sum+=sampleColor;
        ++fresh.count;
        p.rgb=sampleColor;
        p.stamp=(frameNumber&65535u)|(streak<<16);
        seen=true;
    }
}

void ageProbe(inout Probe p,float3 current,uint observedCount,float change) {
    if (p.rgb.x<0.f) return;
    uint age=centerAge(p.stamp,frameNumber);
    if(!age) return;
    // Right after an observation these bits hold its streak, see refreshProbe.
    uint spatial=age==1u?0u:(p.stamp>>16)&31u;
    uint rate=(p.stamp>>21)&7u;
    if(observedCount) {
        // A different texture at the far corner is not proof of motion.
        // Accelerate only after a change at the *same* visible position.
        float delta=visibleDifference(p.rgb,current);
        float disagreement=smoothstep(.04f,.36f,delta);
        uint desired=uint(round(31.f*disagreement));
        spatial=clamp(desired,uint(max(0,int(spatial)-2)),spatial+2u);
        rate=min(7u,rate+uint(round(7.f*disagreement*saturate((change-.012f)*4.f))));
    }
    // Advance from the moment of detection. Shortening the nominal life
    // retroactively would erase an old but still trusted color in one step.
    age=min(4095u,age+(rate+1u)/2u);
    p.stamp=((frameNumber-age)&65535u)|(spatial<<16)|(rate<<21);
}

bool witness(float3 sampleWorld,float3 a,float3 ab,float3 ac,float3 normal,uint kind,out float3 color) {
    color=0;
    float3 v=sampleWorld-eye;
    float w=dot(v,projectionW);
    if(w<=.01f)return false;
    float2 uv=float2(dot(v,projectionX),dot(v,projectionY))/w*float2(.5,-.5)+.5;
    float2 where=uv*float2(width,height)+jitter;
    if(any(where<0)||any(where>=float2(width,height))) return false;
    uint2 pixel=uint2(where);
    float z=cameraW(depthTex[pixel]);
    if (abs(z-w)>max(.002f,.002f*w) || layerCovers(pixel,z)) return false;
    float3 local=rayVector(pixel)*z-(a-eye);
    float tolerance=max(.0015f,.0002f*z);
    if(abs(dot(local,normal))>tolerance) {
        // Some TS4 walls write Z + 0.0001 before the perspective divide.
        // Accept this specific residual only on independently tagged walls.
        if(kind!=2u || (hasMaterial&1u)==0u || B>=-.005f) return false;
        local=rayVector(pixel)*(z*(1.f+.0001f/B))-(a-eye);
        if(abs(dot(local,normal))>tolerance) return false;
    }
    float area=dot(cross(ab,ac),normal);
    float x=dot(cross(local,ac),normal);
    float y=dot(cross(ab,local),normal);
    if(min(area-x-y,min(x,y))<.002f*area)return false;
    float amount,gloss,sun;
    if((hasMaterial&1u)!=0 && !readMaterial(pixel,z,kind,amount,gloss,sun))return false;
    color=incoming(original[pixel].rgb);
    return true;
}

// A narrow wall fragment can miss all four main samples as it crosses
// a viewport or a cabinet. Seek two interior points on that very same
// primitive, requiring agreement in material, plane, occlusion and color.
bool wallInterior(float3 a,float3 ab,float3 ac,float3 normal,inout Probe p) {
    static const float2 uv[9]={
        float2(.25,.25),float2(.5,.25),float2(.25,.5),
        float2(.32,.18),float2(.18,.32),float2(.5,.18),
        float2(.18,.5),float2(.32,.5),float2(.5,.32)
    };
    float3 first=0;
    bool found=false;
    [loop] for (uint j=0;j<9;j++) {
        float3 next;
        if (!witness(a+uv[j].x*ab+uv[j].y*ac,a,ab,ac,normal,2u,next)) continue;
        if (found) {
            float3 diff=abs(sqrt(first)-sqrt(next));
            if(max(diff.x,max(diff.y,diff.z))>.085f) continue;
            p.rgb=.5f*(first+next);
            p.stamp=frameNumber&65535u;
            return true;
        }
        first=next;
        found=true;
    }
    return false;
}

void recoverOutside(Face f,float3 a,float3 b,float3 c,inout Probe p) {
    if ((hasMaterial&1u)==0||f.kind==0||f.kind>4)return;
    // Never switch from an expired measured probe to a full-strength
    // recovered sample. Only a primitive with no measured color since the
    // last geometry reset may borrow this same-frame, off-screen estimate.
    if (f.center.rgb.x>=0 || f.a.rgb.x>=0 || f.b.rgb.x>=0 || f.c.rgb.x>=0) return;
    float3 ab=b-a,ac=c-a;
    if(dot(ab,ab)+dot(ac,ac)<.004f)return;
    // Reject fully clipped triangles without iterating through probes.
    float3 pa=a-eye,pb=b-eye,pc=c-eye;
    float3 qa=float3(dot(pa,projectionX),dot(pa,projectionY),dot(pa,projectionW));
    float3 qb=float3(dot(pb,projectionX),dot(pb,projectionY),dot(pb,projectionW));
    float3 qc=float3(dot(pc,projectionX),dot(pc,projectionY),dot(pc,projectionW));
    float4 va=qa.zzzz+float4(qa.xy,-qa.xy);
    float4 vb=qb.zzzz+float4(qb.xy,-qb.xy);
    float4 vc=qc.zzzz+float4(qc.xy,-qc.xy);
    if(any(max(va,max(vb,vc))<0.f))return;
    static const float2 probes[15]={
        float2(.48,.04),float2(.04,.48),float2(.48,.48),
        float2(.02,.02),float2(.96,.02),float2(.02,.96),
        float2(.24,.02),float2(.02,.24),float2(.74,.02),
        float2(.74,.24),float2(.02,.74),float2(.24,.74),
        float2(.25,.25),float2(.25,.5),float2(.5,.25)
    };
    float3 first=0;
    bool found=false;
    [loop] for (uint i=0;i<15;i++) {
        float3 next;
        if(!witness(a+probes[i].x*ab+probes[i].y*ac,a,ab,ac,f.normal,f.kind,next))continue;
        if (found) {
            float3 diff=abs(sqrt(first)-sqrt(next));
            if(max(diff.x,max(diff.y,diff.z))>.13f)continue;
            p.rgb=.5f*(first+next);
            p.rgb.x=-2.f-p.rgb.x; // Reserved for a same-frame off-screen sample.
            p.stamp=frameNumber;
            return;
        }
        first=next;
        found=true;
    }
}

bool probeChanged(Probe x,Probe y) {return x.stamp!=y.stamp || any(asuint(x.rgb)!=asuint(y.rgb));}

[numthreads(64,1,1)]
void updateFaces(uint id:SV_DispatchThreadID)
{
    if (id>=faceCount) return;
    Face f;
    Face stored=(Face)0;
    float3 a=vertices[id*3], b=vertices[id*3+1], c=vertices[id*3+2];
    // Only the same primitive, topology and lot may retain its radiance.
    // The host uploads a per-ID agreement mask only for partial refreshes.
    bool resetFace=refresh==1u;
    [branch] if (refresh==2u) resetFace=retainProbe[id]==0u;
    if (resetFace) {
        float3 n=cross(b-a,c-a);
        f.normal=n*rsqrt(max(dot(n,n),1.e-24f));
        f.kind=tags[id]&255u;
        Probe invalid={float3(-1.f,-1.f,-1.f),0};
        f.center=f.a=f.b=f.c=invalid;
    } else {
        f=faces[id];
        stored=f;
    }
    // Preserve several short-lived samples on large surfaces. A fully
    // hidden point may borrow color only from the same, static triangle.
    if (history && f.kind!=6 && f.kind!=8 && f.kind!=9 && tags[id]!=0x104u) {
        float3 mean=(a+b+c)*(1.f/3.f);
        uint ageC=centerAge(f.center.stamp,frameNumber);
        uint age=f.center.rgb.x>=0.f ? ageC : 0xffffffffu;
        if (f.a.rgb.x>=0.f) age=min(age,centerAge(f.a.stamp,frameNumber));
        if (f.b.rgb.x>=0.f) age=min(age,centerAge(f.b.stamp,frameNumber));
        if (f.c.rgb.x>=0.f) age=min(age,centerAge(f.c.stamp,frameNumber));
        float loss=returnLoss(f.center.stamp,f.center.rgb.x);
        bool seen=false;
        Fresh fresh=(Fresh)0;
        refreshProbe(f.center,mean,f.normal,f.kind,seen,fresh);
        float extent=max(dot(a-b,a-b),max(dot(a-c,a-c),dot(b-c,b-c)));
        if (extent>.04f) {
            refreshProbe(f.a,lerp(a,mean,.3f),f.normal,f.kind,seen,fresh);
            refreshProbe(f.b,lerp(b,mean,.3f),f.normal,f.kind,seen,fresh);
            refreshProbe(f.c,lerp(c,mean,.3f),f.normal,f.kind,seen,fresh);
        }
        if(fresh.count<4u) {
            float3 current=fresh.sum/float(max(1u,fresh.count));
            ageProbe(f.center,current,fresh.count,fresh.change);
            ageProbe(f.a,current,fresh.count,fresh.change);
            ageProbe(f.b,current,fresh.count,fresh.change);
            ageProbe(f.c,current,fresh.count,fresh.change);
        }
        if(!seen && f.kind==2u && extent>.04f && (hasMaterial&1u)!=0u && (effects&2u))
            seen=wallInterior(a,b-a,c-a,f.normal,f.center);
        // The first newly visible frame uses current RGB only. Restore its
        // weight from the preceding hidden frame without borrowing old color.
        // Never delay an initial sample, reset, expired probe or new material.
        if (seen) {
            if (age>history) loss=0.f;
            else if (age>1u) loss=max(loss,1.f-probeSupport(age-1u,history));
            // At most sixteen confidence codes per observation, even
            // after a long occlusion. RGB above is already current.
            loss=max(0.f,loss-16.f/255.f);
        }
        if (f.center.rgb.x>-2.f)
            f.center.stamp=(f.center.stamp&0xffffffu)|(uint(round(loss*255.f))<<24u);
        // Keep the special negative marker separate from ordinary history.
        // Its off-screen sample is valid for this frame alone.
        if (effects&2u) recoverOutside(f,a,b,c,f.center);
        // A cut, a new mesh or another level of detail starts with full trust
        // in what it sees at once. Rays which end in the picture do not ask.
        const bool known=seen || age<history || (f.center.rgb.x<=-2.f && f.center.stamp==frameNumber);
        // A sample that aged faster than the frames is gone already, too.
        const uint lack=age>=history && age<=0xffffu ? 255u : stored.a.stamp>>24u;
        // Expired probes show nothing, so their return starts from zero. The
        // off-screen estimate comes and goes with the jitter and loses a step.
        const bool measured=max(max(f.center.rgb.x,f.a.rgb.x),max(f.b.rgb.x,f.c.rgb.x))>=0.f;
        const uint rest=resetFace ? (known?0u:255u) : known ? lack-min(lack,memoryStep) :
            measured ? 255u : min(255u,lack+memoryStep);
        f.a.stamp=(f.a.stamp&0xffffffu)|(rest<<24u);
    }
    // Most triangles are out of sight in any one frame. Keep their record.
    if (resetFace || probeChanged(f.center,stored.center) || probeChanged(f.a,stored.a) ||
        probeChanged(f.b,stored.b) || probeChanged(f.c,stored.c)) faces[id]=f;
}

struct Hit {
    float t;
    uint id;
    float2 bary;
};

Hit closest(float3 pos, float3 direction, float lo, float hi) {
    RayDesc r;
    r.Origin=pos;
    r.Direction=direction;
    r.TMin=lo;
    r.TMax=hi;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(scene,RAY_FLAG_NONE,255,r);
    query.Proceed();
    Hit h={-1.f,0,float2(0,0)};
    if (query.CommittedStatus()==COMMITTED_TRIANGLE_HIT) {
        h.t=query.CommittedRayT();
        h.id=query.CommittedInstanceID()+query.CommittedPrimitiveIndex();
        h.bary=query.CommittedTriangleBarycentrics();
    }
    return h;
}

#include "shade_evidence.hlsli"

// Flat plates of the street, such as a drain grate, hang a hand above the
// ground of the game. The stock picture hides the gap. Occlusion under such a
// single low sheet draws a dark rim on the sides that face the eye. Anything
// with a body above its underside keeps the contact shadow.
bool hangingSheet(Hit h,float3 endpoint,float3 dir,float3 n,uint kind) {
    if (kind!=5u && kind!=7u) return false;
    const uint over=faces[h.id].kind;
    if ((over!=4u && over!=8u) || h.t*dot(dir,n)>.25f || abs(dot(faces[h.id].normal,n))<.985f) return false;
    return closest(endpoint,n,.05f,.5f).t<0.f;
}

// Estimate a local correction only where the game's directional term is
// visible. A shadowed stock pixel cannot receive an additional direct shadow.
float sunContact(uint2 cell,float3 position,float3 normal,uint primary,uint kind,float pcf,float3 src,float sunFraction) {
    float cosine=dot(normal,toSun);
    if (sunStrength<=0 || cosine<=.025f || pcf==0 || sunFraction==0 || kind==8) return 0;
    bool measured=pcf>=0;
    if (!measured && sunFraction<0 && kind!=4 && kind!=5 && kind!=6 && kind!=7) return 0;
    float maxRange=measured?sunDistance:min(sunDistance,1.15f);
    float3 tangent=normalize(cross(abs(toSun.y)<.96f?float3(0,1,0):float3(0,0,1),toSun));
    float3 bitangent=cross(toSun,tangent);
    // Same noise as AO with the axes exchanged. An added constant would only
    // turn both patterns by one angle and leave them fully correlated.
    float seed=6.28318530718f*frac(52.982121f*frac(dot(float2(cell.yx)+float2(37.f,17.f),float2(.06711056f,.00583715f))));
    // A fixed pattern draws steps along the edge. DLAA averages a turning one.
    if (any(jitter!=0.f)) seed+=2.39996323f*float(frameNumber&7u);
    float2 rot=float2(cos(seed),sin(seed));
    float sum=0;
    uint samplesHere=sunAngle>0 ? sunSamples : 1;
    [loop] for (uint i=0;i<samplesHere;++i) {
        float aperture=sunAngle*sqrt((i+.5f)/float(samplesHere));
        float3 direction=normalize(toSun+aperture*(rot.x*tangent+rot.y*bitangent));
        Hit caster=closest(position,direction,bias,maxRange);
        if (caster.t>0 && caster.id!=primary) {
            uint tag=faces[caster.id].kind;
            // Do not infer direct sun on an occluded cutaway from room walls.
            // Avoid shadowing from adjacent pavement or a self-hitting terrain tile.
            bool local=tag==3 || tag==4 || tag==6 || tag==8;
            if (local || (measured && (tag==1 || tag==2))) {
                float attenuation=1.f-smoothstep(.22f,1.f,caster.t/maxRange);
                attenuation*=smoothstep(bias,5.f*bias,caster.t);
                if (kind==6 && tag==6) attenuation*=.27f;
                if (tag==8) attenuation*=.8f;
                sum+=attenuation;
            }
        }
        rot=float2(dot(rot,float2(-.73736888f,-.67549029f)),
                   dot(rot,float2(.67549029f,-.73736888f)));
    }
    // The native fraction already contains visibility and the cosine term.
    // It is the entire direct diffuse budget that may be shadowed here.
    if (sunFraction>=0) return sunStrength*(sum/float(samplesHere))*sunFraction;
    float light=dot(src,float3(.3f,.59f,.11f));
    float confidence=measured?pcf*pcf:.32f*smoothstep(.035f,.25f,light);
    // Preserve the diffuse room component on dark materials.
    float lit=lerp(.5f,1.f,smoothstep(.02f,.16f,light));
    return sunStrength * (sum/float(samplesHere))*confidence*lit*saturate(cosine*1.35f);
}

// Legitimate irradiance evidence requires a current raster sample and the
// *same* receiving triangle's stock cascade visibility, never its past color.
float sunOnSecondary(Hit h,float3 position,float3 dir) {
    uint kind=faces[h.id].kind;
    float3 normal=faces[h.id].normal;
    if (dot(normal,dir)>0)normal=-normal;
    float lit=saturate(dot(normal,toSun));
    if (lit<=0 || kind>7) return 0;
    float3 v=position-eye;
    float w=dot(v,projectionW);
    if (w<=.01f) return 0;
    float2 uv=float2(dot(v,projectionX),dot(v,projectionY))/w*float2(.5f,-.5f)+.5f;
    float2 pixel=uv*float2(width,height)+jitter;
    if(any(pixel<0.f)||any(pixel>=float2(width,height))) return 0;
    float gain,gloss,pcf;
    bool valid=readMaterial(uint2(pixel),w,kind,gain,gloss,pcf);
    if (!valid) return 0.f;
    NativeLight measured=nativeLight(uint2(pixel),true,normal,v/w);
    if (measured.sun>=0.f) return measured.sun;
    return lit*max(0.f,pcf);
}

#include "solar_edge.hlsli"

// The pixel of a trace cell that sends the rays. With jitter it visits all four
// pixels in turn and DLAA adds them up. Without jitter nobody averages the
// frames, so the place stays fixed. Everything that asks where a cell lies has
// to ask here.
uint2 cellSpot() {
    [branch] if (stepSize==2u && any(jitter!=0.f)) {
        const uint k=frameNumber&3u;
        return uint2(k==0u||k==3u,k==0u||k==2u);
    }
    return stepSize/2u;
}
uint2 samplePixel(uint2 p) {
    return min(p*stepSize + cellSpot(),uint2(width-1,height-1));
}
// A cell without a receiver keeps two things in the alpha of specMap, between
// -1.6 and -2.3: for how many frames it had none, and if it was in its first
// light before. Its four pixels take turns, so one empty frame proves nothing.
struct Vacancy {uint frames; bool fresh;};
Vacancy readVacancy(float stored) {
    Vacancy v={0u,stored<0.f && stored>-2.5f};
    if (stored<-1.5f && stored>-2.5f) {
        const uint code=min(7u,uint(round((-1.6f-stored)*10.f)));
        v.frames=(code&3u)+1u;
        v.fresh=code>3u;
    }
    return v;
}
float nextVacancy(Vacancy v) {
    return -1.6f-.1f*float(min(3u,v.frames)+(v.fresh && v.frames<3u?4u:0u));
}

#include "../hydro/hydro.hlsli"
static const float lowStep=.06f; // the side of a slab up to this height counts as an edge of the floor
#include "shade_reflection.hlsli"
#include "lobe.hlsli"
#include "../lamps/lamps.hlsli"

struct TraceCell {float4 effect,plane,spec,cell;};

// False if the hydro layer has already written the maps of this cell.
bool traceCell(uint2 p,inout TraceCell o)
{
    uint2 pixel=samplePixel(p);
    float w=cameraW(depthTex[pixel]);
    // The host serializes both UAV passes and resets on grid changes.
    // Each thread touches just its own old cell before writing it.
    // -3 had a receiver in the previous frame, only its ray had no color.
    Vacancy vacancy=readVacancy(specMap[p].w);
    if (refresh==1u) vacancy=(Vacancy)0;
    const uint turns=stepSize==2u && any(jitter!=0.f)?4u:1u;
    bool uncovered=vacancy.fresh || vacancy.frames>=turns;
    o.spec=float4(0,0,0,nextVacancy(vacancy));
    float3 ray=rayVector(pixel);
    float scale=length(ray);
    float3 d=ray/scale;
    float paneW,amount;
    float3 paneNormal;
    bool pane=frontPane(pixel,w,d,paneNormal,paneW,amount);
    [branch] if (!pane && (hasMaterial&8u)!=0) {
        effectMap[p]=0;
        planeMap[p]=0;
        specMap[p]=o.spec;
        if (traceHydro(p,pixel,w)) return false;
    }
    Hit primary={0.f,0xffffffffu,float2(0,0)};
    Face face=(Face)0;
    float3 n;
    if (pane) {
        w=paneW;
        n=paneNormal;
        primary.t=w*scale;
        face.kind=glassKind;
    } else {
        float2 marker;
        if (nativeOnly(pixel,w,marker) || w<=0 || w>128.f) return true;
        float distance=w*scale;
        float delta=max(.004f,w*relTol)*scale;
        // Never allow an off-camera or restored cutaway face as a primary.
        primary=closest(eye,d,max(.001f,distance-delta),distance+delta);
        if (primary.t<0) return true;
        face=faces[primary.id];
        if (face.kind==9) return true;
        n=face.normal;
        if (dot(n,n)<.95f) return true;
        if (dot(n,d)>0) n=-n;
    }
    float3 position=eye+d*primary.t+n*bias;
    float3 src=incoming(original[pixel].rgb);
    o.plane=float4(packNormal(n),0,primary.t/scale);
    if (debug==1 || debug==2) {
        float3 id=face.kind==1 ? float3(.28,.92,.44) : face.kind==2 ? float3(.44,.55,.95)
              : face.kind==3 ? float3(1,.48,.16) : face.kind==4 ? float3(.93,.88,.4)
              : face.kind==5 ? float3(.28,.66,.42) : face.kind==7 ? float3(.9,.2,.7)
              : face.kind==8 ? float3(.1,.83,.88) : pane ? float3(.1,.75,1) : .6f;
        o.effect=float4(debug==1 ? id : n*.5f+.5f,metaCode(face.kind,0,0,-1,false,0,0));
        return true;
    }

    bool receiver=((reflectMask & 4095u) & (1u<<min(31u,face.kind)))!=0;
    float gloss,amplitude,pcf;
    bool valid=readMaterial(pixel,w,face.kind,amplitude,gloss,pcf);
    NativeLight native=nativeLight(pixel,valid,n,d);
    if (pane) {
        amplitude=sqrt(amount); gloss=1.f; valid=true; receiver=true;
    }
    float gain=pane ? amount : drainedGain(face.kind,surfaceGain(face.kind,amplitude,valid),n);
    float meta=metaCode(face.kind,gloss,amplitude,pcf,native.sun>=0,0,0);
    receiver=receiver && gain>.0001f;
    if (debug==9) {
        o.effect=float4(amplitude,valid?gloss:0,valid?1.f:0.f,meta);
        return true;
    }
    if (debug==11) {
        float light=pcf<0?.5f:pcf;
        o.effect=float4(light,light,light,meta);
        return true;
    }
    float shadow=0;
    if (!pane && sunStrength>0 && (debug==0 || debug==7 || debug==10))
        shadow=sunContact(p,position,native.normal,primary.id,face.kind,pcf,src,native.sun);
    float edge=0;
    if (!pane && sunSoftening>0 && (debug==0 || debug==7 || debug==13))
        edge=transitionGain(pixel,eye+d*primary.t,n,src,face.kind,pcf,amplitude,gloss,native.sun);
    if (edge<0) edge=min(0.f,edge+shadow);
    const float softened=edge;
    // The negative side of penumbra softening also consumes direct sun.
    // Send it through the same full-resolution sun budget as the contact
    // shadow. Otherwise a 2x2 cell can darken an already shaded neighbor.
    if (native.sun>=0.f && edge<0.f) {
        shadow-=edge;
        edge=0.f;
    }
    float rawShadow=shadow/max(.0001f,sunStrength*native.sun);
    float2 stock=0.f; // sun over room light by the rays, confidence
    [branch] if (!pane && (debug==0 || debug==7 || debug==10 || debug==13)) {
        stock=stockEdge(p,pixel,eye+d*primary.t,n,face.kind,pcf,native.sun);
        edge*=1.f-stock.y;
    }
    if (debug==13) {
        o.effect=float4(saturate(.5f+3.f*softened).xxx,meta);
        o.cell=float4(stock,0.f,0.f);
        return true;
    }
    if (debug==10) {
        meta=metaCode(face.kind,gloss,amplitude,pcf,native.sun>=0,0,rawShadow);
        o.effect=float4(shadow.xxx,meta);
        o.cell=float4(stock,0.f,0.f);
        return true;
    }
    float3 extra=0;
    bool litBounce=sunStrength>0 && sunBounce>0 && (hasMaterial&2u)!=0 && ((effects&4)!=0 || debug==12);
    float3 indirect=0;
    float occ=0.f;
    if (!pane && ((effects&5)!=0 || debug==3 || debug==5 || debug==12)) {
        float3 tangent=normalize(cross(abs(n.y)<.96f?float3(0,1,0):float3(0,0,1),n));
        float3 bitangent=cross(n,tangent);
        // Nine rotations in a tile of 3x3 cells. The resolve window is as large,
        // so every pixel sees all nine and the pattern of a few rays cancels.
        static const float turns[9]={0,5,7, 4,8,3, 2,1,6};
        float angle=.69813170080f*turns[(p.y%3u)*3u+p.x%3u];
        float2 rot=float2(cos(angle),sin(angle));
        bool bounce=(effects&4)!=0 || debug==5 || debug==12;
        float limit=bounce?max(radius,indirectDistance):radius;
        [loop]
        for (uint s=0;s<samples;++s) {
            float u=(s+.5f)/float(samples);
            float3 dir=sqrt(1.f-u)*n+sqrt(u)*(tangent*rot.x+bitangent*rot.y);
            Hit h=closest(position,dir,bias,limit);
            if (h.t>=0.f && h.id!=primary.id) {
                float3 endpoint=position+dir*h.t;
                uint evidenceType=0;
                if (bounce && h.t<indirectDistance) {
                    float3 energy;
                    float confidence;
                    evidenceType=radiance(h,endpoint,energy,confidence);
                    if (evidenceType) {
                        float weight=saturate(1.f-h.t/indirectDistance);
                        float3 contribution=energy*(weight*weight*confidence);
                        indirect+=contribution;
                        if (litBounce && evidenceType==1)
                            extra+=contribution*sunOnSecondary(h,endpoint,dir);
                    }
                }
                if (h.t<radius && faces[h.id].kind!=9 && !hangingSheet(h,endpoint,dir,n,face.kind)) {
                    // Without native SSAO data, do not shadow contacts already
                    // visible to the stock screen-space occlusion pass.
                    bool known=evidenceType==1;
                    if (native.sun<0 && !(bounce && h.t<indirectDistance)) {
                        float3 discardColor;
                        known=observed(endpoint,discardColor,faces[h.id].normal,faces[h.id].kind);
                    }
                    float visibility=1.f-h.t/radius;
                    if (native.sun>=0 || !known) occ+=visibility*visibility;
                }
            }
            rot=float2(dot(rot,float2(-.73736888f,-.67549029f)),
                       dot(rot,float2(.67549029f,-.73736888f)));
        }
        occ/=float(samples);
        indirect/=float(samples);
        extra*=sunStrength*sunBounce*(1.f-.8f*saturate(dot(n,toSun)))/float(samples);
    }
    SpecularRay spec=(SpecularRay)0;
    float response=0;
    float packed=0;
    if (wantSpecular() && receiver) {
        float spread=lobeWidth(face.kind,gloss);
        response=fresnelWeight(face.kind,-dot(d,native.normal),gain,spread);
        spec=traceGloss(primary.id,face.kind,position,d,n,native.normal,primary.t/scale,primary.t,
                        imageWidth(face.kind,gloss),response,uncovered);
        if (!pane && (face.kind==3u || face.kind==4u) && primary.id<staticCount)
            spec.support=boundSlim(spec.support,response,spec.color,src,
                slimFacet(vertices[primary.id*3u],vertices[primary.id*3u+1u],vertices[primary.id*3u+2u]));
        o.spec=packSpec(spec,response);
        o.plane=float4(packNormal(n),spec.virtualW,primary.t/scale);
        // The donor bound of this cell, for rays that travel to neighbors.
        packed=packRange(spec.range,boundCoarse(1.f,spec.virtualW,response).a);
    }
    o.cell=float4(stock,0.f,packed);
    // Native visibility and measured sun may change even within a 2x2 cell.
    // Send raw occlusion through the spatial filter instead of baking those
    // lighting factors into the low-resolution correction.
    meta=metaCode(face.kind,gloss,amplitude,pcf,native.sun>=0,occ,rawShadow);
    float ao=(effects&1u)!=0 && native.sun<0 ? missingOcclusion(occ,1.f,0.f) : 0;
    float3 change=-ao;
    if (effects&4) change+=indirectStrength*indirect;
    if (sunStrength>0) {
        change+=native.sun>=0 ? edge : (edge-shadow)*(1.f-ao);
        if (effects&4) change+=min(.22f,indirectStrength*2.f*extra);
    }
    if (debug==3) change=1.f-occ;
    if (debug==4) change=sqrt(max(0.f,spec.color));
    if (debug==5) change=sqrt(max(0.f,indirect));
    if (debug==6) change=sourceColor(spec.source);
    if (debug==12) change=saturate(sqrt(max(0.f,extra))*3.f);
    o.effect=float4(change,meta);
    return true;
}

[numthreads(8,8,1)]
void traceScreen(uint2 p:SV_DispatchThreadID)
{
    if (p.x*stepSize>=width || p.y*stepSize>=height) return;
    TraceCell o;
    o.effect=o.plane=o.cell=0;
    o.spec=0;
    [branch] if (traceCell(p,o)) {
        effectMap[p]=o.effect;
        planeMap[p]=o.plane;
        specMap[p]=o.spec;
        cellMap[p]=o.cell;
    }
}

// The filter of one pixel reads 9 or 17 trace cells from three FP16 maps.
// Its neighbors read almost the same cells. A group of 8x8 pixels loads its
// window once (8x8 cells at step 2, 12x12 at step 1) and shares it.
struct ComposeCell {
    float3 normal; float offset;  // plane of the receiver, relative to the eye
    float3 change; float code;
    float4 spec;
    float w; float marker;
    float2 stock;
};
groupshared ComposeCell windowCells[144];
groupshared ComposeCell liveCells[64];
groupshared uint windowMixed;
groupshared uint windowStock; // 1 = a cell near the edge of a stock shadow
static int2 windowFirst;
static int windowSide;

ComposeCell loadCell(int2 q) {
    ComposeCell c=(ComposeCell)0;
    [branch] if (all(q>=0) && all(uint2(max(q,0))*stepSize<uint2(width,height))) {
        float4 k=planeMap[q];
        c.w=k.w;
        [branch] if (k.w>0.f) {
            float4 effect=effectMap[q];
            c.normal=unpackNormal(k.xy);
            c.offset=dot(c.normal,rayVector(samplePixel(uint2(q)))*k.w);
            c.marker=k.z;
            c.change=effect.rgb;
            c.code=effect.a;
            c.spec=lobeMap[q];
            c.stock=cellMap[q].xy;
        }
    }
    return c;
}
ComposeCell sharedCell(uint at) {
    if (liveWindow) return liveCells[at&63u];
    return windowCells[at];
}
ComposeCell windowCell(int2 q) {
    int2 at=q-windowFirst;
    return sharedCell(uint(at.y*windowSide+at.x));
}
// True if every test of specular.hlsli passes with a weight of one for this
// pair of cells. Most groups see one wall or one floor and nothing else.
bool sameSurface(ComposeCell a,ComposeCell b) {
    return a.w>0.f && b.w>0.f && a.code<0.f && b.code<0.f &&
        ((f32tof16(a.code)^f32tof16(b.code))&0x7f00u)==0u &&
        // Equal normals keep the distance of any pixel to both planes within
        // the sum of two .4 bounds. The ordinary path cuts off at 1.35. A
        // tolerance here would grow with the length of the view vector.
        all(a.normal==b.normal) &&
        abs(a.offset-b.offset)<.4f*max(.005f,relTol*min(a.w,b.w)) &&
        (a.spec.w>=0.f)==(b.spec.w>=0.f) && a.spec.w!=-.5f && a.marker>=0.f &&
        // All or none of the taps agree on the distance of the image.
        (a.marker>0.f)==(b.marker>0.f) &&
        abs(a.marker-b.marker)<=.45f*max(.08f,.035f*min(a.marker,b.marker));
}

// Filtered lamp light of the four nearest cells on the plane of this pixel.
float4 lampAt(uint2 p,int2 cell,float3 ng,float3 rel,float scale,uint kind) {
    float2 at=(float2(p)-float2(cellSpot()))/float(stepSize);
    int2 base=int2(floor(at));
    float2 t=at-float2(base);
    float4 sum=0.f;
    float total=0.f;
    [unroll] for (int i=0;i<4;++i) {
        int2 d=int2(i&1,i>>1);
        const ComposeCell tap=windowCell(base+d);
        if (tap.w<=0.f || metaKind(tap.code)!=kind) continue;
        float weight=(d.x?t.x:1.f-t.x)*(d.y?t.y:1.f-t.y)+.01f;
        weight*=smoothstep(.8f,.95f,dot(ng,tap.normal));
        weight*=saturate(2.f-abs(tap.offset-dot(tap.normal,rel))/scale);
        [branch] if (weight<=0.f) continue;
        sum+=weight*lampSoft[base+d];
        total+=weight;
    }
    return total>1.e-3f?sum/total:lampSoft[cell];
}

// Two planes meet at an edge. The normal of the drawn material tells which one
// this pixel shows. Zero = not measured. The replay draws no people and no
// hidden props, the maps under them hold the surface behind. The depth stamp
// tells the two apart.
float3 drawnNormal(uint2 p,float w) {
    [branch] if ((hasMaterial&5u)!=5u) return 0.f;
    const float2 stamp=materialTex[p].ba;
    const uint packed=(uint(round(stamp.y*255.f))<<8u)|uint(round(stamp.x*255.f));
    if (abs(w-exp2(float(packed&8191u)/512.f-6.f))>max(.002f,w*.0017f)) return 0.f;
    const float4 encoded=nativeTex[p];
    return any(encoded.rg!=0.f)?unpackNormal(encoded.rg*2.f-1.f):0.f;
}

// At the edge of two surfaces the trace cell of a pixel can lie on the other
// one. Take the nearest cell on the plane which this pixel really shows, or the
// edge gets steps of a whole cell and a dotted line at the foot of a wall.
bool ownCell(uint2 p,float w,float3 rel,float scale,inout int2 cell,inout ComposeCell middle) {
    const float3 drawn=drawnNormal(p,w);
    const bool known=any(drawn!=0.f);
    const bool empty=middle.w<=0.f || metaKind(middle.code)==glassKind;
    if (!empty && abs(middle.offset-dot(middle.normal,rel))<=scale*1.35f &&
        (!known || abs(dot(drawn,middle.normal))>=.6f)) return false;
    float best=1.e6f;
    int2 found=0;
    [loop] for (int i=0;i<9;++i) {
        const int2 q=cell+int2(i%3,i/3)-1;
        const ComposeCell tap=windowCell(q);
        const uint own=metaKind(tap.code);
        if (tap.w<=0.f || !own || own>7u || abs(tap.offset-dot(tap.normal,rel))>scale ||
            (known && abs(dot(drawn,tap.normal))<.9f)) continue;
        const float2 away=float2(p)-float2(cellSpot())-float2(q*int(stepSize));
        if (dot(away,away)<best) {best=dot(away,away);found=q;}
    }
    if (best>=1.e6f) return false;
    const ComposeCell donor=windowCell(found);
    [branch] if (middle.w<=0.f) {
        // The sky behind an outline hides nothing. A sample on this very plane
        // that found no receiver does: the object is not in the geometry.
        const uint2 at=samplePixel(uint2(cell));
        const float own=cameraW(depthTex[at]);
        if (own>0.f && abs(donor.offset-dot(donor.normal,rayVector(at)*own))<=scale) return false;
    }
    cell=found;
    middle=donor;
    return true;
}

// A slab on wet ground has a side a few pixels high. The side mirrors the dark
// street behind the viewer and draws a black line between two bright floors,
// with steps of a whole trace cell along it. Take the light of the nearest cell
// of the floor that this pixel was drawn with, or else of the other one. Both
// floors have to be in view, so the riser of a real staircase stays what it is.
bool lowEdge(uint2 p,float w,float3 rel,ComposeCell middle,inout int2 cell,inout uint surface) {
    [branch] if ((hasMaterial&1u)==0u || w<=0.f) return false;
    const float2 stamp=materialTex[p].ba;
    const uint packed=(uint(round(stamp.y*255.f))<<8u)|uint(round(stamp.x*255.f)),drawn=packed>>13u;
    [branch] if (drawn!=1u && drawn!=5u && drawn!=7u) return false;
    [branch] if (middle.w>0.f && metaKind(middle.code)==drawn && abs(middle.normal.y)>=.5f) return false;
    if (abs(w-exp2(float(packed&8191u)/512.f-6.f))>max(.002f,w*.0017f)) return false;
    const int2 around=int2(p/stepSize);
    float low=1.e6f,high=-1.e6f,best=1.e6f;
    int2 found=0;
    // The upper floor may lie above the window of this pixel. The last taps ask
    // for its height only.
    [loop] for (int i=0;i<29;++i) {
        const bool beyond=i>=25;
        if (beyond && (best>=1.e6f || high-low>=.004f)) break;
        const int2 q=around+(beyond ? int2(0,22-i) : int2(i%5,i/5)-2);
        ComposeCell tap;
        [branch] if (beyond) tap=loadCell(q);
        else tap=windowCell(q);
        const uint own=metaKind(tap.code);
        if (tap.w<=0.f || abs(tap.normal.y)<.9f || (own!=1u && own!=5u && own!=7u)) continue;
        const float height=dot(tap.normal,rel)-tap.offset;
        if (abs(height)>lowStep) continue;
        low=min(low,height);high=max(high,height);
        const float2 away=float2(p)-float2(cellSpot())-float2(q*int(stepSize));
        // A ray that found no color has nothing to lend.
        const float far=dot(away,away)+(own==drawn?0.f:1000.f)+(tap.spec.w>0.f?0.f:4000.f);
        if (!beyond && far<best) {best=far;found=q;}
    }
    if (best>=1.e6f || high-low<.004f || high-low>lowStep) return false;
    cell=found;
    surface=drawn;
    return true;
}

// On an outline the trace cell of a pixel can lie on the other surface. The
// pixel then stays without any traced light, only the lamp shadow of its own
// surface goes on, or a bright line would remain around everything.
float lampEdge(uint2 p,int2 cell,float w,float shown) {
    float3 rel=rayVector(p)*w,ng=0.f,drawn=drawnNormal(p,w);
    bool known=any(drawn!=0.f);
    float scale=max(.005f,relTol*w),total=0.f,best=0.f;
    float4 sum=0.f;
    uint kind=0u;
    [loop] for (int i=0;i<9;++i) {
        int2 q=cell+int2(i%3,i/3)-1;
        const ComposeCell tap=windowCell(q);
        uint own=metaKind(tap.code);
        if (tap.w<=0.f || !own || own>7u) continue;
        float weight=saturate(1.5f-abs(tap.offset-dot(tap.normal,rel))/scale);
        float2 away=float2(p)-float2(cellSpot())-float2(q*int(stepSize));
        weight/=1.f+dot(away,away);
        if (known) weight*=.01f+smoothstep(.5f,.9f,abs(dot(drawn,tap.normal)));
        [branch] if (weight<=0.f) continue;
        sum+=weight*lampSoft[q];
        total+=weight;
        if (weight>best) {best=weight;kind=own;ng=tap.normal;}
    }
    [branch] if (total<=0.f || all(sum.rgb<=0.f)) return 0.f;
    float gain,gloss,pcf;
    bool valid=readMaterial(p,w,kind,gain,gloss,pcf);
    NativeLight native=nativeLight(p,valid,ng,normalize(rel));
    return lampLoss(p,w,sum/total,kind,saturate(native.sun),native.visibility,shown);
}

// False if the hydro layer has already written the pixel. Both targets get a
// single write: a second one to the same texel orders all work around it.
#ifdef TS4_GLOW
#include "../glow/glow.hlsli"
#endif
bool composePixel(uint2 p,inout float4 shown,inout float4 motionVector)
{
    float4 src=original[p];
    src.rgb=saturate(src.rgb); // exact for UNORM, finite for anything else
    float4 fallback=debug?float4(0,0,0,src.a):src;
    if (debug==7 || debug==13) fallback.rgb=.5f;
    if (debug==8) fallback=float4(0,0,0,-1);
    float w=cameraW(depthTex[p]);
    float3 d=normalize(rayVector(p));
    float3 paneNormal;
    float paneW,amount;
    bool pane=frontPane(p,w,d,paneNormal,paneW,amount);
    if (!pane && composeHydro(p,w,src,fallback)) return false;
    float2 marker=0;
    bool preserve=!pane && nativeOnly(p,w,marker);
    if (preserve) {
        shown=fallback;return true;
    }
    if (pane) w=paneW;
    if (w<=0 || w>128.f) {
        shown=fallback;return true;
    }

#ifdef TS4_GLOW
    lampFlame=pane?0.f:glowVeil(p,w,incoming(src.rgb));
#endif
    int2 cell=int2(p/stepSize);
    ComposeCell middle=windowCell(cell);
    float3 rel=rayVector(p)*w;
    float scale=max(.005f,relTol*w);
    // The four pixels of a cell take turns. On an outline this one may have
    // looked past the surface of this pixel, at the sky or through a pane.
    [branch] if (windowMixed!=0u && !pane) ownCell(p,w,rel,scale,cell,middle);
    // The place that lends its traced light to this pixel.
    uint2 spot=p;
    float3 spotRel=rel;
    bool moved=false;
    uint surface=0u;
    [branch] if (windowMixed!=0u && !pane && debug!=1 && debug!=2 && lowEdge(p,w,rel,middle,cell,surface)) {
        middle=windowCell(cell);
        spot=samplePixel(uint2(cell));
        spotRel=rayVector(spot)*middle.w;
        moved=true;
    }
    float4 centralEffect=float4(middle.change,middle.code);
    uint kind=metaKind(centralEffect.a);
    float3 ng=middle.normal;
    if (middle.w<=0.f || (kind==glassKind)!=pane || abs(middle.offset-dot(ng,spotRel))>scale*1.35f || (pane && dot(ng,paneNormal)<.9995f)) {
        [branch] if ((hasMaterial&32u)!=0 && !pane && debug==0) {
            const float3 lit=incoming(src.rgb);
            const float lost=lampEdge(p,cell,w,max(lit.r,max(lit.g,lit.b)));
            if (lost>0.f) fallback.rgb=sqrt(saturate(lit*(1.f-lost)));
        }
#ifdef TS4_GLOW
        [branch] if (!pane && debug==0) {
            const float3 seen=incoming(fallback.rgb),more=glowEdge(p,cell,w,seen);
            if (any(more>0.f)) fallback.rgb=sqrt(saturate(seen+more));
        }
#endif
        shown=fallback;return true;
    }
    if (debug==8) {shown=readSpec(cell);return true;}
    float3 change=centralEffect.rgb;
    if (debug==1 || debug==2 || debug==4 || debug==6 || debug==9 || debug==11) {
        shown=float4(saturate(change),src.a);return true;
    }

    // One trace cell can straddle a footprint, stain or the carpet edge.
    // Re-read the destination material after geometric validation, including
    // its original depth and class. Unconfirmed pixels never reflect.
    float amplitude,gloss,pcf;
    bool valid=readMaterial(p,w,moved?surface:kind,amplitude,gloss,pcf);
    // The light of the other floor has the sharpness of that floor.
    if (moved && surface!=kind) gloss=metaGloss(middle.code);
    NativeLight native=nativeLight(p,valid,ng,d);
    if (pane) {
        native.normal=paneNormal;
        amplitude=sqrt(amount); gloss=1.f; valid=true;
    }
    float gain=pane ? amount : drainedGain(kind,surfaceGain(kind,amplitude,valid),ng);
    float spread=lobeWidth(kind,gloss);
    float response=fresnelWeight(kind,-dot(d,native.normal),gain,spread);
    float4 reflection=middle.spec;
    bool eligible=false;
    float virtualW=middle.marker;
    float2 occlusion=0;
    float2 stock=0.f;
    const bool unknownRay=reflection.a==-.5f;
    #include "specular.hlsli"
    // A known surface of unknown color is not a hole in the image. Let only
    // the soft edge of its neighbors in. A wide lobe was resolved before.
    if (unknownRay) reflection*=.25f;
    reflection=applyReceiver(reflection,response);
    float missing=0.f;
    if (native.sun>=0) {
        float shadow=occlusion.y*sunStrength*native.sun;
        // The same light of the room, with the sun that the rays found.
        shadow=lerp(shadow,1.f-(1.f+stock.x)*(1.f-native.sun),stock.y);
        if (debug==10) change=shadow;
        // Both methods together, as the picture gets them.
        if (debug==13) change=lerp(change,.5f+3.f*((1.f+stock.x)*(1.f-native.sun)-1.f),stock.y);
        if (debug==0 || debug==7) {
            if (effects&1u) missing=missingOcclusion(occlusion.x,native.visibility,native.sun);
            change-=missing;
            change-=shadow;
        }
    }
    // Lamp shadows take their share of the light of this very pixel.
    float dimmed=0.f;
    [branch] if ((hasMaterial&32u)!=0 && !pane && (debug==0 || debug==7)) {
        const float4 lamps=moved ? lampSoft[cell] : lampAt(p,cell,ng,rel,scale,kind);
        const float3 lit=incoming(src.rgb);
        const float shownLight=max(lit.r,max(lit.g,lit.b));
        dimmed=lampLoss(p,w,lamps,kind,saturate(native.sun),native.visibility*(1.f-missing),shownLight);
        // The shade of the sky and the sun takes nothing from a flame either.
        [branch] if (debug==0 && lampFlame>0.f) {
            const float room=lampY(lampRoomLight(p,w)),sun=saturate(native.sun);
            [branch] if (room>0.f) change*=lerp(1.f,lampBare(room+room*sun/max(.004f,1.f-sun),shownLight),lampFlame);
            else if (lamps.a>1.e-5f && lampNight>.5f) change*=lerp(1.f,lampBare(lampAmbient+lamps.a,shownLight),lampFlame);
        }
        // The trace cell of an edge pixel may lie on the other of two planes.
        [branch] if (windowMixed!=0u) {
            float3 drawn=drawnNormal(p,w);
            if (any(drawn!=0.f) && abs(dot(drawn,ng))<.6f) dimmed=lampEdge(p,cell,w,shownLight);
        }
    }
    if (debug==10) change=1.f-change;
    if (pane) change=debug==13u ? .5f : 0.f;
    float3 direct=max(0.f,incoming(src.rgb)*(1.f+change))*(1.f-dimmed);
    float3 delta=boundWet(boundRough(reflection.rgb-reflection.a*direct,direct,kind,gloss),direct,kind,gain,-dot(d,native.normal));
    float3 exposure=direct+delta;
#ifdef TS4_GLOW
    float3 glowing=0.f;
    [branch] if (!pane && (debug==0 || debug==7)) {
        const float3 seen=incoming(src.rgb);
        bool other=false;
        [branch] if (windowMixed!=0u) {
            const float3 drawn=drawnNormal(p,w);
            other=any(drawn!=0.f) && abs(dot(drawn,ng))<.6f;
        }
        if (other) glowing=glowEdge(p,cell,w,seen);
        else glowing=glowLight(p,w,glowAt(p,cell,ng,rel,scale,kind),kind,saturate(native.sun),seen);
        // The share of the pixel that shows a mirror image is no matte surface.
        glowing*=1.f-saturate(reflection.a);
        exposure+=glowing;
    }
#endif
    uint motionKind=motionClass(kind,ng);
    // Terrain can supply motion only for a depth-confirmed horizontal
    // rain puddle. Snow and dry soil have no matching packed wet selector.
    if (kind==5u && !(valid && amplitude>0.f && gloss>=.999f && ng.y>=.995f && (hasMaterial&2u)!=0)) {
        motionKind=0;
        virtualW=0;
    }
    if (dot(native.normal,ng)<.998f || pane || !eligible) virtualW=0;
    if (debug==0 && virtualW>0 && (hasMaterial&64u)!=0) motionVector=detailWitness(p,w,virtualW,motionKind,direct,reflection);
    if (debug==7) change=.5f+3.f*(exposure-incoming(src.rgb));
    float3 color=debug ? saturate(change) : sqrt(saturate(exposure));
    if (debug==0 && all(change==0) && all(dimmed==0) && reflection.a==0
#ifdef TS4_GLOW
        && all(glowing==0.f)
#endif
        ) color=src.rgb;
    shown=float4(color,src.a);
    return true;
}

void composeGroup(uint2 p,uint2 group,uint lane) {
    windowFirst=int2(group*(8u/stepSize))-2;
    windowSide=int(8u/stepSize+4u);
    uint entry;
    [loop] for (entry=lane;entry<uint(windowSide*windowSide);entry+=64u) {
        const ComposeCell own=loadCell(windowFirst+int2(entry%uint(windowSide),entry/uint(windowSide)));
        if (liveWindow) liveCells[entry&63u]=own;
        else windowCells[entry]=own;
    }
    if (lane==0u) windowMixed=windowStock=0u;
    GroupMemoryBarrierWithGroupSync();
    const ComposeCell typical=sharedCell(uint((windowSide/2)*(windowSide+1)));
    uint differs=0u,edges=0u;
    [loop] for (entry=lane;entry<uint(windowSide*windowSide);entry+=64u) {
        const ComposeCell own=sharedCell(entry);
        if (!sameSurface(own,typical)) differs=1u;
        if (own.stock.y>0.f) edges=1u;
    }
    if (differs!=0u) InterlockedOr(windowMixed,1u);
    if (edges!=0u) InterlockedOr(windowStock,1u);
    GroupMemoryBarrierWithGroupSync();
    if (p.x>=width||p.y>=height) return;
    float4 shown=0,motionVector=0;
    if (composePixel(p,shown,motionVector)) outputTex[p]=shown;
    if ((hasMaterial&64u)!=0) reflectionMotion[p]=motionVector;
}

[numthreads(8,8,1)]
void composeScreen(uint2 p:SV_DispatchThreadID,uint2 group:SV_GroupID,uint lane:SV_GroupIndex)
{
    composeGroup(p,group,lane);
}

[numthreads(8,8,1)]
void composeLive(uint2 p:SV_DispatchThreadID,uint2 group:SV_GroupID,uint lane:SV_GroupIndex)
{
    activeInspection=0u;
    activeStep=2u;
    liveWindow=true;
    composeGroup(p,group,lane);
}
