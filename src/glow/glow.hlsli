// Light of neon, signs, lit panels and running screens on the things around
// them. The game draws these surfaces bright, but they shine on nothing.
//
//   colourGlow   colour of every shape as the picture shows it, kept while the
//                shape is out of sight and smoothed over time
//   pickGlow     the first shapes that have a colour, each comes and goes slowly
//   traceGlow    per trace cell: one or two shadow rays straight to a point of
//                one of the shapes, chosen by how much it can add here
//   filterGlow   joins the 4x4 set of interleaved samples
//   glowLight    per pixel: this light times the colour of the surface
//
// Coloured lamps of the game are shapes as well. Their meshes carry no light of
// their own, their place and colour come from the script.
// Flames of candles and fireplaces are lamps as well, by a mark of the script.
// They shine at any time, wider than a bulb and warm.
// The shapes come from glow/lights.h. Requires lamps/lamps.hlsli.
struct GlowLight {
    float3 centre; float hu;
    float3 u; float hv;
    float3 v; float hw;
    float3 area; float weight;
    float stop; uint slot; float follow; uint fresh;
};
cbuffer GlowParameters : register(b3) {
    uint glowCount; float glowStrength; uint glowFlames,glowPad;
    GlowLight glowList[96];
    float4 glowFire[4];
};
struct GlowPoint {float3 position; uint normal;};
struct GlowState {float3 rgb; float seen; float3 slow; float shown;}; // seen counts sightings up to 64
StructuredBuffer<GlowPoint> glowPoints : register(t11);
RWStructuredBuffer<GlowState> glowState : register(u12);
RWTexture2D<float4> glowRaw : register(u13);  // light found by the rays, light without any shadow
RWTexture2D<float4> glowSoft : register(u14); // a below zero in both: the cell is a light itself

// Behind the 256 slots: glowState[256].seen is the number of picked shapes, then
// each has its colour with all weights and its place in the list. Behind them
// the share of every slot, which moves slowly to the one the processor asks for.
static const uint glowPicked=256u,glowMost=40u,glowHeld=glowPicked+1u+glowMost;

// Added to the place of a flame in the list.
static const float glowFlame=128.f;

#ifndef GLOW_RAYS
#define GLOW_RAYS 2
#endif
static const uint glowRays=GLOW_RAYS;
static const float glowPi=3.14159265f;

groupshared float4 glowSeen[32];
groupshared uint glowPlain[32]; // the place shows a surface which only reflects

// Models with a sign or a flame hold clear cards of the same program as well.
// The picture shows the wall behind them, a surface with a measured light which
// is brighter than the surface. What shines itself has no measured light or
// is brighter than that.
bool glowShines(uint2 pixel,float w,float3 shine) {
    const float3 room=lampRoomLight(pixel,w);
    const float light=max(room.r,max(room.g,room.b));
    return light<=0.f || max(shine.r,max(shine.g,shine.b))>.95f*light;
}

// One group per shape. The mean over the visible places times the whole area
// is the power of the shape, dark parts of its texture count as dark.
[numthreads(32,1,1)]
void colourGlow(uint2 id:SV_GroupID,uint lane:SV_GroupIndex) {
    const GlowLight e=glowList[min(id.x,95u)];
    const GlowPoint s=glowPoints[id.x*32u+lane];
    float4 value=0.f;
    uint plain=0u;
    const float3 v=s.position-eye;
    const float w=dot(v,projectionW);
    [branch] if (w>.01f && e.follow>=0.f) {
        const float2 uv=float2(dot(v,projectionX),dot(v,projectionY))/w*float2(.5f,-.5f)+.5f;
        const float2 pix=uv*float2(width,height)+jitter;
        [branch] if (all(pix>=1.f) && all(pix<float2(width,height)-1.f)) {
            const float z=cameraW(depthTex[uint2(pix)]);
            [branch] if (abs(z-w)<=max(.006f,w*relTol)) {
                const float3 shine=incoming(original[uint2(pix)].rgb);
                if (glowShines(uint2(pix),z,shine)) value=float4(shine,1.f);
                else plain=1u;
            }
        }
    }
    glowSeen[lane]=value;
    glowPlain[lane]=plain;
    GroupMemoryBarrierWithGroupSync();
    if (lane!=0u || id.x>=glowCount) return;
    float4 sum=0.f;
    uint surface=0u;
    [loop] for (uint i=0u;i<32u;++i) {sum+=glowSeen[i];surface+=glowPlain[i];}
    // A clear card in front of a wall and of brightly lit logs shows mostly the
    // wall. It is dark, whatever the few places on the logs say.
    if (float(surface)>sum.a) sum=float4(0.f,0.f,0.f,float(surface));
    GlowState state=glowState[e.slot];
    if (e.fresh!=0u) state=(GlowState)0;
    [branch] if (e.follow<0.f) {
        state.rgb=state.seen>0.f?lerp(state.rgb,s.position,1.f/12.f):s.position;
        state.slow=state.rgb;
        state.seen=64.f;
    } else if (sum.a>0.f) {
        float3 now=sum.rgb/sum.a;
        // A corner of the shape at the border of the picture says little.
        const float part=saturate(sum.a/8.f);
        // Another part of a sign, or a gleam on it, is no reason for a leap. A
        // screen may change its picture.
        [branch] if (e.follow>.05f && state.seen>0.f) {
            const float top=max(state.rgb.r,max(state.rgb.g,state.rgb.b)),leap=lerp(1.f,.02f+.35f*top,state.shown);
            now=clamp(now,state.rgb-leap,state.rgb+leap);
        }
        state.seen=min(64.f,state.seen+part);
        // The first sightings make an average, later ones follow slowly.
        state.rgb=lerp(state.rgb,now,max(e.follow,1.f/max(1.f,state.seen))*(state.seen>part?part:1.f));
        state.slow=lerp(state.slow,now,max(.1f*e.follow,1.f/max(1.f,state.seen))*(state.seen>part?part:1.f));
    } else if (state.seen>0.f) {
        // Out of sight a screen settles at its usual colour.
        state.rgb=lerp(state.rgb,state.slow,1.f/120.f);
    }
    // A shape that comes into sight for the first time lights up in a moment.
    if (state.seen>0.f) state.shown=min(1.f,state.shown+1.f/24.f);
    glowState[e.slot]=state;
}

float3 glowColour(GlowLight e,out float bright) {
    const GlowState state=glowState[e.slot];
    const float3 c=state.rgb*(state.shown*state.shown*(3.f-2.f*state.shown));
    // Lit walls in the same model as a neon tube are no light source.
    bright=smoothstep(.02f,.16f,max(c.r,max(c.g,c.b)));
    return c*bright;
}

[numthreads(1,1,1)]
void pickGlow() {
    uint used=0u,rank=0u;
    [loop] for (uint i=0u;i<glowCount;++i) {
        const GlowLight e=glowList[i];
        float bright;
        const float3 plain=glowColour(e,bright);
        const bool shines=lampY(plain)*e.weight>1.e-5f;
        if (shines) ++rank;
        // The order follows the camera. A place is won within the first 32 and
        // lost behind the 36th, and the light takes half a second for either.
        float held=e.fresh!=0u?0.f:glowState[glowHeld+e.slot].seen;
        const float want=shines && rank<=(held>0.f?36u:32u)?e.weight:0.f;
        held=clamp(want,held-1.f/30.f,held+1.f/30.f);
        GlowState share=(GlowState)0;
        share.seen=held;
        glowState[glowHeld+e.slot]=share;
        const float3 c=plain*held;
        [branch] if (used>=glowMost || lampY(c)<=1.e-5f) continue;
        ++used;
        GlowState picked=(GlowState)0;
        picked.rgb=c;
        picked.seen=float(i);
        // How much of a light it is. The rest is a surface like any other.
        picked.slow=held*bright;
        // A lamp of the game needs nothing else: its place, the square of its
        // reach, and its size in the colour.
        [branch] if (e.follow<0.f) {
            picked.rgb*=e.area.x;
            picked.slow=e.centre;
            picked.shown=e.area.y*e.area.y;
            if (e.follow<-1.5f) picked.seen+=glowFlame;
        }
        glowState[glowPicked+used]=picked;
    }
    GlowState head=(GlowState)0;
    head.seen=float(used);
    glowState[glowPicked]=head;
}

// A lamp of the game is a small ball. Within 80 cm it gets no brighter.
static const float glowHousing=.60f;
float glowBall(float d2,float reach2,float seen,uint kind) {
    const float far=d2/reach2,fade=saturate(1.f-far*far);
    // Its own housing keeps the brightness the game has given it. So does the
    // hearth, the game lights the stone around the fire brightly.
    const bool hearth=seen>=glowFlame && reach2>55.f;
    // A wall of the house beside the opening is no part of the hearth. The game
    // gives it nothing extra, and without the fire it is greyer than the wall
    // farther away. It gets no brighter than at two thirds of a metre.
    [branch] if (hearth && kind==2u) return fade*fade/((max(d2,.45f)+.64f)*glowPi);
    return fade*fade*smoothstep(hearth?.16f:.06f,hearth?.90f:.16f,d2)/((d2+.64f)*glowPi);
}
// Neon on a wall hangs a hand's breadth in front of it and is a metre long. A
// single point would graze the wall.
float glowSlant(float slant) { return saturate(slant*12.f)*(max(0.f,slant)+.25f)/1.25f; }
float glowSide(GlowLight e,float3 d) {
    return length(float3(dot(d,e.u),dot(d,e.v),dot(d,cross(e.u,e.v)))*e.area);
}

// Light of one shape without shadows. Close to a long tube the integral over
// its length has to be exact, or the sampling noise grows without limit.
float glowOpen(GlowLight e,float3 colour,float3 position,float3 normal) {
    const float3 v=position-e.centre;
    const float t=dot(v,e.u),s=dot(v,e.v);
    const float3 off=v-t*e.u;
    const float gap=max(0.f,abs(s)-e.hv);
    const float across=dot(off-s*e.v,off-s*e.v);
    const float near=sqrt(max(4.e-4f,across+gap*gap+.35f*e.hv*e.hv));
    const float lo=atan((-e.hu-t)/near),hi=atan((e.hu-t)/near);
    const float mid=clamp(t+near*tan(.5f*(lo+hi)),-e.hu,e.hu);
    float3 to=e.centre+mid*e.u+clamp(s,-e.hv,e.hv)*e.v-position;
    const float inv=rsqrt(max(dot(to,to),4.e-4f));
    to*=inv;
    // The middle can lie below the horizon while an end still shines in.
    const float3 a=e.centre+e.hu*e.u-position,b=e.centre-e.hu*e.u-position;
    const float rim=max(dot(normal,a)*rsqrt(max(1.e-6f,dot(a,a))),dot(normal,b)*rsqrt(max(1.e-6f,dot(b,b))));
    const float slant=max(saturate(dot(normal,to)+.3f*saturate(e.hv*inv)),.3f*saturate(rim));
    return lampY(colour)*glowSide(e,to)*slant*(hi-lo)/(2.f*e.hu*near*glowPi);
}

// True where glowOpen is certain to stay below the reach of the shape: too far
// for its power, or all of it below the horizon. v is the place of the receiver
// in the axes of the shape. Costs a few products, glowOpen has two arctangents.
bool glowBeyond(GlowLight e,float3 colour,float3 position,float3 normal,float3 v) {
    const float3 gap=max(0.f,v-float3(e.hu,e.hv,0.f));
    const float most=lampY(colour)*max(e.area.x,max(e.area.y,e.area.z))*glowStrength;
    if (1.02f*most<.0008f*glowPi*dot(gap,gap)) return true;
    return dot(normal,e.centre-position)+e.hu*abs(dot(normal,e.u))+e.hv*(abs(dot(normal,e.v))+.3f)<-.001f;
}

// Place along one side, denser where the receiver is close.
float glowAlong(float t,float near,float half,float x,out float density) {
    const float lo=atan((-half-t)/near),hi=atan((half-t)/near);
    const float at=t+near*tan(lerp(lo,hi,x));
    density=near/(max(1.e-5f,hi-lo)*(near*near+(at-t)*(at-t)));
    return clamp(at,-half,half);
}

// Light of one random place of the shape over the density of that place.
float3 glowBulb(GlowState lamp,float3 position,float3 normal,uint kind,float2 x) {
    const float3 v=lamp.slow-position;
    const float d2=dot(v,v);
    const float slant=dot(normal,v)*rsqrt(max(d2,4.e-4f));
    [branch] if (slant<=0.f || d2>=lamp.shown) return 0.f;
    const float3 value=lamp.rgb*(glowBall(d2,lamp.shown,lamp.seen,kind)*glowSlant(slant));
    // A soft edge comes from a ball of 12 cm, or of up to 20 cm for a flame.
    const bool flame=lamp.seen>=glowFlame;
    const float size=flame?.025f*sqrt(lamp.shown):.12f;
    const float z=2.f*x.x-1.f,turn=2.f*glowPi*x.y,ring=sqrt(max(0.f,1.f-z*z));
    float3 ray=v+min(size,.4f*sqrt(d2))*float3(ring*cos(turn),z,ring*sin(turn));
    // The ball of a lamp on this very wall does not reach into the wall.
    ray+=normal*max(0.f,min(.02f,.5f*dot(v,normal))-dot(ray,normal));
    const float d=length(ray);
    [branch] if (d<=4.f*bias) return value;
    const Hit caster=closest(position,ray/d,bias,d-bias);
    [branch] if (caster.t<=0.f) return value;
    const uint blocker=faces[caster.id].kind;
    // The housing lets its light out. A wall behind it does not.
    const float rest=d-caster.t;
    float cover=1.f;
    [branch] if (blocker==4u) {
        // A neon sign is up to two metres high with the lamp in the middle. The
        // game drops it from the scene while it is just outside of the picture,
        // so its light must not depend on it.
        const float3 off=ray*(rest/d);
        const float body=min(smoothstep(glowHousing,glowHousing+.20f,rest),
                             max(smoothstep(.45f,.60f,length(off.xz)),smoothstep(1.05f,1.30f,abs(off.y))));
        // Logs and a grate stand close to the flame. The masonry around the
        // opening and the hood above it keep their shadow.
        cover=flame?smoothstep(.35f,.55f,rest):body;
    }
    const bool flat=kind==1u || kind==2u || kind==5u || kind==7u;
    if (!flat) cover*=smoothstep(bias,5.f*bias,caster.t);
    if (kind==6u && blocker==6u) cover*=.6f*smoothstep(.10f,.60f,caster.t);
    if (blocker==8u) cover*=.7f;
    return value*(1.f-cover);
}

float3 glowSample(GlowLight e,float3 colour,float3 position,float3 normal,uint kind,float2 x) {
    const float3 v=position-e.centre;
    const float t=dot(v,e.u),s=dot(v,e.v);
    const float3 off=v-t*e.u-s*e.v;
    const float gap=max(0.f,abs(s)-e.hv);
    float first,second;
    const float at=glowAlong(t,sqrt(max(4.e-4f,dot(off,off)+gap*gap)),e.hu,x.x,first);
    const float side=glowAlong(s,sqrt(max(4.e-4f,dot(off,off)+(at-t)*(at-t))),e.hv,x.y,second);
    const float3 ray=at*e.u+side*e.v-v;
    const float d2=max(dot(ray,ray),4.e-4f),d=sqrt(d2);
    const float3 dir=ray/d;
    const float slant=dot(normal,dir);
    [branch] if (slant<=0.f) return 0.f;
    float3 value=colour*(glowSide(e,dir)*slant/(d2*glowPi*4.f*e.hu*e.hv*first*second));
    // A surface never gets more than the shape itself shines.
    value*=min(1.f,lampY(colour)/max(1.e-6f,lampY(value)));
    const float last=d-e.stop;
    [branch] if (last<=2.f*bias) return value;
    const Hit caster=closest(position,dir,bias,last);
    [branch] if (caster.t<=0.f) return value;
    // The shape does not stand in its own way.
    [branch] if (caster.id<staticCount && (tags[caster.id]==0x204u || tags[caster.id]==0x104u)) {
        const float3 q=caster.t*dir-ray+at*e.u+side*e.v;
        if (abs(dot(q,e.u))<e.hu+.03f && abs(dot(q,e.v))<e.hv+.03f && abs(dot(q,cross(e.u,e.v)))<e.hw+.03f) return value;
    }
    const uint blocker=faces[caster.id].kind;
    const bool flat=kind==1u || kind==2u || kind==5u || kind==7u;
    float cover=flat?1.f:smoothstep(bias,5.f*bias,caster.t);
    if (kind==6u && blocker==6u) cover*=.6f*smoothstep(.10f,.60f,caster.t);
    if (blocker==8u) cover*=.7f;
    return value*(1.f-cover);
}

[numthreads(8,8,1)]
void traceGlow(uint2 p:SV_DispatchThreadID) {
    if (any(p>=lobeSize(0u))) return;
    float4 result=0.f;
    const float4 plane=planeMap[p];
    const uint kind=metaKind(effectMap[p].a);
    [branch] if (plane.w>0.f && kind && kind<=7u) {
        const uint2 pixel=samplePixel(p);
        // The game moves the depth of its walls back by a thousandth, 1 cm at
        // 10 m. A ray from there ends in the wall itself. The first ray of
        // traceScreen has found the true distance.
        const float w=plane.w;
        const float3 n=unpackNormal(plane.xy);
        // It is kept in half precision, up to 1/2048 beside the truth. The lift has
        // to be larger, or a wall takes its own light away for some frames.
        const float3 position=eye+rayVector(pixel)*w+n*(bias+.0006f*w);
        float share[glowMost];
        float total=0.f;
        float self=0.f;
        const uint used=uint(glowState[glowPicked].seen);
        [loop] for (uint i=0u;i<used;++i) {
            share[i]=0.f;
            const GlowState picked=glowState[glowPicked+1u+i];
            const float3 to=picked.slow-position;
            // Most lamps of a lot are too far away or behind the surface.
            [branch] if (picked.shown>0.f) {
                const float d2=dot(to,to),slant=dot(to,n);
                [branch] if (d2>=picked.shown || slant<=0.f) continue;
                const float open=lampY(picked.rgb)*glowBall(d2,picked.shown,picked.seen,kind)*glowSlant(slant*rsqrt(max(d2,4.e-4f)));
                share[i]=open*smoothstep(.0008f,.0040f,open*glowStrength);
                total+=share[i];
                continue;
            }
            const GlowLight e=glowList[uint(picked.seen)];
            const float3 v=abs(float3(dot(position-e.centre,e.u),dot(position-e.centre,e.v),dot(position-e.centre,cross(e.u,e.v))));
            const bool inside=all(v<=float3(e.hu,e.hv,e.hw)+.008f+bias);
            if (inside) self=max(self,picked.slow.x);
            const float3 colour=picked.rgb;
            float y=0.f;
            // The frame of a lamp gets nothing from the lamp in it.
            [branch] if (!inside && !glowBeyond(e,colour,position,n,v)) {
                y=glowOpen(e,colour,position,n);
                // Ends the reach of a shape softly, there is no haze over the rest.
                y*=smoothstep(.0008f,.0040f,y*glowStrength);
            }
            share[i]=y;
            total+=y;
        }
        // A tube keeps the brightness the game has given it, and so does the dark
        // frame of the same program, which has no room light. A wall in the same
        // box is a surface like any other.
        const float3 shine=incoming(original[pixel].rgb);
        // By day and in bright rooms the added light would be invisible.
        const float room=lampY(lampRoomLight(pixel,cameraW(depthTex[pixel])));
        if (!((room<=0.f || max(shine.r,max(shine.g,shine.b))>.10f) && glowShines(pixel,cameraW(depthTex[pixel]),shine))) self=0.f;
        const float level=room>0.f?room:max(.06f,lampY(incoming(original[pixel].rgb)));
        const float worth=smoothstep(.010f,.040f,total*glowStrength/level);
        [branch] if (self>.995f) result.a=-1.f;
        else if (worth>0.f) {
            float3 sum=0.f;
            const uint tile=lampTile(p);
            const float turn=any(jitter!=0.f)?float(frameNumber&7u)*.125f:0.f;
            [loop] for (uint k=0u;k<glowRays;++k) {
                const uint index=k*16u+tile;
                float pick=(float(index)+.5f)/float(glowRays*16u)*total;
                uint which=0u;
                [loop] for (uint j=0u;j<used;++j) {
                    which=j;
                    if (pick<share[j]) break;
                    pick-=share[j];
                }
                const GlowState picked=glowState[glowPicked+1u+which];
                const GlowLight e=glowList[uint(picked.seen)&127u];
                [branch] if (share[which]<=0.f) continue;
                const float3 colour=picked.rgb;
                const float2 x=frac(float2(index*.7548777f,index*.5698403f)+.5f+turn);
                [branch] if (picked.shown>0.f) {
                    const float3 to=picked.slow-position;
                    const float d2=dot(to,to),plain=lampY(picked.rgb)*glowBall(d2,picked.shown,picked.seen,kind)*glowSlant(dot(to,n)*rsqrt(max(d2,4.e-4f)));
                    sum+=glowBulb(picked,position,n,kind,x)*(total/max(1.e-7f,plain));
                    continue;
                }
                // share holds the soft end of the reach as well.
                const float open=glowOpen(e,colour,position,n);
                sum+=glowSample(e,colour,position,n,kind,x)*(total/max(1.e-7f,open));
            }
            // A shape that comes or goes changes from one to the other in the
            // half second its own light takes. A leap would show on all of it.
            result=float4(sum*((1.f-self)*worth/float(glowRays)),total);
        }
    }
    glowRaw[p]=result;
}

[numthreads(8,8,1)]
void filterGlow(uint2 p:SV_DispatchThreadID,uint2 group:SV_GroupID,uint lane:SV_GroupIndex) {
    const int2 first=int2(group*8u)-3;
    if (lane==0u) lampAny=0u;
    GroupMemoryBarrierWithGroupSync();
    uint seen=0u;
    [loop] for (uint entry=lane;entry<196u;entry+=64u) {
        const int2 q=first+int2(entry%14u,entry/14u);
        LampCell c=(LampCell)0;
        [branch] if (all(q>=0) && all(uint2(max(q,0))<lobeSize(0u))) {
            c.light=glowRaw[q];
            const float4 k=planeMap[q];
            [branch] if (k.w>0.f && c.light.a>0.f) {
                c.normal=unpackNormal(k.xy);
                c.offset=dot(c.normal,rayVector(samplePixel(uint2(q)))*k.w);
                c.w=k.w;
                seen=1u;
            }
        }
        lampCells[entry]=c;
    }
    if (seen!=0u) InterlockedOr(lampAny,1u);
    GroupMemoryBarrierWithGroupSync();
    if (any(p>=lobeSize(0u))) return;
    const int2 own=int2(p)-first;
    const LampCell middle=lampCells[own.y*14+own.x];
    float4 result=float4(0.f,0.f,0.f,min(0.f,middle.light.a));
    [branch] if (lampAny!=0u && middle.w>0.f) {
        const float3 rel=rayVector(samplePixel(p))*middle.w;
        const float slack=1.f/(.02f+.006f*middle.w);
        float3 sum=0.f;
        float total=0.f;
        // Every place of the 4x4 set counts once in the widest tent.
        [loop] for (int i=0;i<49;++i) {
            const int2 d=int2(i%7,i/7)-3;
            const LampCell c=lampCells[(own.y+d.y)*14+own.x+d.x];
            if (c.w<=0.f) continue;
            float weight=float((4-abs(d.x))*(4-abs(d.y)));
            weight*=smoothstep(.45f,.85f,dot(middle.normal,c.normal));
            weight*=saturate(1.5f-abs(c.offset-dot(c.normal,rel))*slack);
            sum+=weight*c.light.rgb;
            total+=weight*c.light.a;
        }
        // The unshadowed light of this very cell keeps the falloff sharp.
        result=float4(total>0.f?sum*(middle.light.a/total):0.f,1.f);
    }
    glowSoft[p]=result;
}

// How surely the flame of a hearth is drawn over this pixel, 0 for nearly all.
// The view has to pass through the flame before it ends at the surface, and
// fire has hardly any of its weakest channel. White stone and wood in the same
// place have more, their shadows stay.
float glowVeil(uint2 p,float w,float3 lit) {
    [branch] if (glowFlames==0u) return 0.f;
    const float most=max(lit.r,max(lit.g,lit.b)),least=min(lit.r,min(lit.g,lit.b));
    const float hue=smoothstep(.75f,.90f,1.f-least/max(most,1.e-4f))*smoothstep(.05f,.20f,most);
    [branch] if (hue<=0.f) return 0.f;
    // A flame is about twice as high as wide.
    const float3 shape=float3(1.f,.55f,1.f),ray=rayVector(p)*shape;
    float veil=0.f;
    [loop] for (uint i=0u;i<min(glowFlames,4u);++i) {
        const float3 to=(glowFire[i].xyz-eye)*shape;
        const float at=dot(to,ray)/dot(ray,ray);
        [branch] if (at>0.f && at<w+.5f) veil=max(veil,1.f-smoothstep(.35f,.60f,length(to-at*ray)));
    }
    return veil*hue;
}

// True if a cell around the pixel belongs to a luminous shape.
static bool glowBeside=false;

// Colour of the surface times the light, on top of what the pixel shows. The
// colour is the picture over its measured light. Without a measurement assume
// a plain surface, darker where the picture is dark.
float3 glowLight(uint2 p,float w,float3 light,uint kind,float sun,float3 lit) {
    [branch] if (all(light<=0.f)) return 0.f;
    const float brightest=max(lit.r,max(lit.g,lit.b));
    const float3 room=lampRoomLight(p,w);
    const float y=lampY(room);
    // Unknown room light beside a sign is the edge of the sign.
    [branch] if (y<=0.f && glowBeside) return 0.f;
    float3 colour;
    [branch] if (y>0.f) {
        const float direct=y*sun/max(.004f,1.f-sun);
        colour=lit/max(.03f,lerp(room,y,.3f)+direct);
        // The colour of a flame in front says nothing about the surface.
        [branch] if (lampFlame>0.f) colour*=lerp(1.f,lampBare(y+direct,brightest),lampFlame);
    } else {
        colour=lit/(1.6f*brightest+.10f);
        [branch] if (lampFlame>0.f) colour*=lerp(1.f,.15f,lampFlame*smoothstep(.60f,1.f,brightest));
    }
    colour*=min(1.f,.8f/max(1.e-4f,max(colour.r,max(colour.g,colour.b))));
    float3 added=glowStrength*colour*light;
    [branch] if (kind==6u) {
        // Skin and hair take a tint, never a second key light.
        const float limit=.12f*brightest+.002f,top=max(added.r,max(added.g,added.b));
        added*=limit*(1.f-exp(-top/limit))/max(1.e-6f,top);
    }
    return added*saturate(1.f-lit);
}

float3 glowAt(uint2 p,int2 cell,float3 ng,float3 rel,float scale,uint kind) {
    const float4 own=glowSoft[cell];
    [branch] if (own.a<0.f || all(own.rgb<=0.f)) return 0.f;
    const float2 at=(float2(p)-float2(cellSpot()))/float(stepSize);
    const int2 base=int2(floor(at));
    const float2 t=at-float2(base);
    float4 sum=0.f;
    float total=0.f;
    [unroll] for (int i=0;i<4;++i) {
        const int2 d=int2(i&1,i>>1);
        const ComposeCell tap=windowCell(base+d);
        if (tap.w>0.f && glowSoft[base+d].a<0.f) {glowBeside=true;continue;}
        if (tap.w<=0.f || metaKind(tap.code)!=kind) continue;
        float weight=(d.x?t.x:1.f-t.x)*(d.y?t.y:1.f-t.y)+.01f;
        weight*=smoothstep(.8f,.95f,dot(ng,tap.normal));
        weight*=saturate(2.f-abs(tap.offset-dot(tap.normal,rel))/scale);
        [branch] if (weight<=0.f) continue;
        const float4 light=glowSoft[base+d];
        sum+=weight*light;
        total+=weight;
    }
    return total>1.e-3f?sum.rgb/total:own.rgb;
}

// The same for a pixel whose own trace cell lies on another surface.
float3 glowEdge(uint2 p,int2 cell,float w,float3 lit) {
    const float3 rel=rayVector(p)*w,drawn=drawnNormal(p,w);
    const bool known=any(drawn!=0.f);
    const float scale=max(.005f,relTol*w);
    float total=0.f,best=0.f;
    bool lamp=false;
    float3 sum=0.f;
    uint kind=0u;
    [loop] for (int i=0;i<9;++i) {
        const int2 q=cell+int2(i%3,i/3)-1;
        const ComposeCell tap=windowCell(q);
        const uint own=metaKind(tap.code);
        if (tap.w<=0.f || !own || own>7u) continue;
        float weight=saturate(1.5f-abs(tap.offset-dot(tap.normal,rel))/scale);
        const float2 away=float2(p)-float2(cellSpot())-float2(q*int(stepSize));
        weight/=1.f+dot(away,away);
        if (known) weight*=.01f+smoothstep(.5f,.9f,abs(dot(drawn,tap.normal)));
        [branch] if (weight<=0.f) continue;
        const float4 light=glowSoft[q];
        if (light.a<0.f) glowBeside=true;
        sum+=weight*max(0.f,light.rgb);
        total+=weight;
        if (weight>best) {best=weight;kind=own;lamp=light.a<0.f;}
    }
    if (total<=0.f || lamp) return 0.f;
    float gain,gloss,pcf;
    const bool valid=readMaterial(p,w,kind,gain,gloss,pcf);
    return glowLight(p,w,sum/total,kind,valid?saturate(nativeLight(p,valid,drawn,normalize(rel)).sun):0.f,lit);
}
