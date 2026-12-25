// Shadows of the lamps of the lot. The game adds the light of every lamp to
// its light maps without any occlusion, so nothing in a room stands on the
// floor at night. This file only removes light that the game has added. The
// colour, the falloff and every unshadowed pixel stay as they are.
//
//   traceLamps   per trace cell: light of the lamps that a ray finds blocked,
//                in the units of the stock light map, and their whole light
//   filterLamps  joins the 4x4 set of interleaved area samples
//   lampLoss     per pixel: the blocked part of the room light measured here
//
// Requires Hit, closest(), faces[], planeMap and effectMap of screen_rt.hlsl.
struct LampEmitter {
    float3 position; float reach;
    float3 power; float inner;
    float3 axis; float outerCos;
    float bottom; float top; float stop; float innerCos;
    uint4 roomsLo, roomsHi;
};

cbuffer LampParameters : register(b1) {
    uint lampCount; float lampStrength; float lampNight; uint lampGeneration;
    float2 lampOrigin; float lampInvStep; uint lampWindows;
    float3 lampLower; float lampPad0;
    float3 lampUpper; float lampPad1;
    uint4 lampGrid[60];
    LampEmitter lampList[32];
};
Texture2D<float3> roomTex : register(t10);   // stock light without the sun, 0 = not measured
RWTexture2D<float4> lampRaw : register(u10); // blocked lamp light, luminance of all lamp light
RWTexture2D<float4> lampSoft : register(u11);

// Room light that no lamp produces, in light map units. A shadow stops here.
static const float lampAmbient=.045f;
// Light that returns from the walls and the ceiling into a shadow.
static const float lampBounce=.12f;
static const uint lampRays=4u;

float lampY(float3 v) { return dot(v,float3(.2126f,.7152f,.0722f)); }
float3 lampFacing(uint id) { return faces[id].normal; }
// Plain floor plates of the game, marked by scene/screen_scene.h.
bool lampSlab(uint id) { return tags[id]==0x304u; }

float lampMaskBit(uint4 lo,uint4 hi,uint2 p) {
    uint which=p.y>>1;
    uint word=(which<4u)?lo[which&3u]:hi[which&3u];
    return float((word>>(((p.y&1u)<<4u)+p.x))&1u);
}

// Bilinear coverage smooths the room grid at diagonal walls. The DXR ray
// below still has to clear the actual surfaces, including restored walls.
float lampRoom(LampEmitter e,float2 pos) {
    float2 texel=clamp(pos*(4.f/3.f)-floor(e.position.xz*(4.f/3.f))+7.5f,0.f,15.f);
    uint2 a=uint2(texel),b=min(15u,a+1u);
    float2 t=frac(texel);
    float v0=lerp(lampMaskBit(e.roomsLo,e.roomsHi,a),
                  lampMaskBit(e.roomsLo,e.roomsHi,uint2(b.x,a.y)),t.x);
    float v1=lerp(lampMaskBit(e.roomsLo,e.roomsHi,uint2(a.x,b.y)),
                  lampMaskBit(e.roomsLo,e.roomsHi,b),t.x);
    return smoothstep(.5f,.85f,lerp(v0,v1,t.y));
}

// Daylight of a window as the game adds it (PS eb657c95): all of it from the
// middle, nothing behind the wall. Near the window it is up to twice as strong.
// lampDay brings it down to what is left of the measured light.
static float lampDay=1.f;
bool lampPane(LampEmitter e) { return e.outerCos<-2.5f; }
float3 lampSky(LampEmitter e,float3 position,float3 normal) {
    if (position.y<e.bottom || position.y>e.top) return 0.f;
    const float3 v=e.position-position;
    const float d2=dot(v,v),front=dot(v,e.axis),nl=dot(normal,v);
    if (nl<=0.f || front<=0.f || d2>=e.reach*e.reach || d2<=1.e-4f) return 0.f;
    const float inv=rsqrt(d2);
    const float weight=(e.reach-d2*inv)/(e.reach-e.inner)*saturate(nl*inv)*smoothstep(0.f,.25f,front*inv);
    [branch] if (weight<=0.f) return 0.f;
    return e.power*(weight*lampRoom(e,position.xz));
}

// What the stock light map holds for this lamp (PS d842fb67 and cf8f2263).
float3 lampLight(LampEmitter e,float3 position,float3 normal) {
    [branch] if (lampWindows!=0u && lampPane(e)) return lampDay*lampSky(e,position,normal);
    if (position.y<e.bottom || position.y>e.top) return 0.f;
    float3 v=e.position-position;
    float d2=dot(v,v),nl=dot(normal,v);
    if (nl<=0.f || d2>=e.reach*e.reach || d2<=(e.stop+.04f)*(e.stop+.04f)) return 0.f;
    float inv=rsqrt(d2),d=d2*inv;
    float weight=saturate((e.reach-d)/(e.reach-e.inner))*saturate(nl*inv);
    if (e.outerCos>=0.f)
        weight*=saturate((dot(e.axis,v)*inv-e.outerCos)/max(.001f,e.innerCos-e.outerCos));
    weight*=smoothstep(e.stop+.04f,e.stop+.18f,d);
    [branch] if (weight<=0.f) return 0.f;
    return e.power*(weight*lampRoom(e,position.xz));
}

// Share of one area lamp that objects hide. The samples of a 4x4 set of cells
// form one spiral over the disc, filterLamps adds them up again.
// lampSpread returns the width of the penumbra on the receiver in metres, times
// the light that is hidden.
static float lampSpread=0.f;
float lampHidden(LampEmitter e,uint lamp,float3 position,float3 normal,uint kind,uint tile,uint rays) {
    float3 toLamp=e.position-position;
    float3 forward=normalize(toLamp);
    float3 side=normalize(cross(abs(forward.y)<.9f?float3(0,1,0):float3(1,0,0),forward));
    float3 up=cross(forward,side);
    float size=clamp(e.stop*.75f,.10f,.25f);
    float hidden=0.f,spread=0.f;
    // Floors, walls and roads are flat and cannot shadow themselves. The shadow
    // of a chair leg starts right at the leg there. A rug or a puddle that lies
    // on the floor keeps the soft start.
    bool flat=kind==1u || kind==2u || kind==5u || kind==7u;
    [loop] for (uint i=0u;i<rays;++i) {
        float index=float(i*16u+tile);
        float angle=index*2.39996323f+float(lamp)*1.7f;
        float r=size*sqrt((index+.5f)/float(rays*16u));
        float3 ray=toLamp+r*(cos(angle)*side+sin(angle)*up);
        float d=length(ray);
        Hit caster=closest(position,ray/d,bias,max(2.f*bias,d-e.stop));
        [branch] if (caster.t<=0.f) continue;
        uint blocker=faces[caster.id].kind;
        // The drawn wall can lie some millimetres behind the wall of the scene.
        // The rounding of the depth then decides whether the ray starts inside
        // of it. That own surface is no obstacle, the search goes on behind it.
        [branch] if ((blocker==1u || blocker==2u || blocker==5u || blocker==7u || (blocker==4u && lampSlab(caster.id))) &&
                     caster.t*dot(ray,normal)<.03f*d && abs(dot(lampFacing(caster.id),normal))>.9f) {
            caster=closest(position,ray/d,caster.t+bias,max(caster.t+2.f*bias,d-e.stop));
            if (caster.t<=0.f) continue;
            blocker=faces[caster.id].kind;
        }
        // The light map of a room ends at its walls. A wall in between means
        // the mask was too coarse, there is no lamp light to remove.
        if (blocker!=3u && blocker!=4u && blocker!=6u && blocker!=8u) continue;
        [branch] if (blocker==4u && lampSlab(caster.id)) continue;
        float rest=d-caster.t;
        float cover=smoothstep(bias,5.f*bias,caster.t);
        [branch] if (flat && cover<1.f && abs(lampFacing(caster.id).y)<.7f) cover=1.f;
        cover*=smoothstep(e.stop,e.stop+.25f,rest); // body of the lamp
        // A wide shade reaches further out. The game lets its light through on
        // all sides, so upright parts around the bulb are no casters. The
        // table under a lamp is flat and stays one.
        [branch] if (blocker==4u && rest<.48f && cover>0.f) {
            float3 facing=lampFacing(caster.id);
            cover*=lerp(smoothstep(.34f,.48f,rest),1.f,smoothstep(.5f,.8f,abs(facing.y)));
        }
        // Hair, brows and collars must not draw on a face.
        if (kind==6u && blocker==6u) cover*=.6f*smoothstep(.30f,.90f,caster.t);
        if (blocker==8u) cover*=.7f;
        // People and what they carry need a clear footing on a dark floor. The
        // whole share of the lamp stays the limit, as at full strength.
        if (blocker==6u && (kind==1u || kind==5u || kind==7u)) cover*=clamp(1.f/lampStrength,1.f,1.33f);
        hidden+=cover;
        spread+=cover*caster.t/max(.05f,rest);
    }
    lampSpread=2.f*size*spread/float(rays);
    return hidden/float(rays);
}

// Share of a window that objects hide, with the samples all over its area.
float lampShaded(LampEmitter e,uint lamp,float3 position,float3 normal,uint kind,uint tile,uint rays) {
    const float3 side=normalize(cross(float3(0,1,0),e.axis));
    const float2 size=float2(e.innerCos,e.stop);
    const bool flat=kind==1u || kind==2u || kind==5u || kind==7u;
    float hidden=0.f,spread=0.f;
    [loop] for (uint i=0u;i<rays;++i) {
        const float index=float(i*16u+tile);
        const float2 x=(frac(float2(index*.7548777f,index*.5698403f)+.5f+float(lamp)*.27f)*2.f-1.f)*.9f*size;
        float3 ray=e.position+x.x*side-position;ray.y+=x.y;
        // The lower part of a large window can lie below the receiver.
        ray+=normal*max(0.f,.02f-dot(ray,normal));
        const float d=length(ray);
        const float3 dir=ray/d;
        const float slant=max(.05f,dot(dir,e.axis));
        Hit caster=closest(position,dir,bias,max(2.f*bias,d-.05f));
        [branch] if (caster.t<=0.f) continue;
        uint blocker=faces[caster.id].kind;
        [branch] if ((blocker==1u || blocker==2u || blocker==5u || blocker==7u || (blocker==4u && lampSlab(caster.id))) &&
                     caster.t*dot(dir,normal)<.03f && abs(dot(lampFacing(caster.id),normal))>.9f) {
            caster=closest(position,dir,caster.t+bias,max(caster.t+2.f*bias,d-.05f));
            if (caster.t<=0.f) continue;
            blocker=faces[caster.id].kind;
        }
        if (blocker!=3u && blocker!=4u && blocker!=6u && blocker!=8u) continue;
        [branch] if (blocker==4u && lampSlab(caster.id)) continue;
        float cover=smoothstep(bias,5.f*bias,caster.t);
        [branch] if (flat && cover<1.f && abs(lampFacing(caster.id).y)<.7f) cover=1.f;
        // Frame, glass, sill and curtain belong to the window.
        cover*=smoothstep(.15f,.40f,(d-caster.t)*slant);
        if (kind==6u && blocker==6u) cover*=.6f*smoothstep(.30f,.90f,caster.t);
        if (blocker==8u) cover*=.7f;
        hidden+=cover;
        spread+=cover*caster.t/max(.05f,d-caster.t);
    }
    lampSpread=2.f*max(size.x,size.y)*spread/float(rays);
    return hidden/float(rays);
}
static float lampPaneShare=0.f; // of the hidden light, what comes from windows

// tile 0..15 is the place inside the 4x4 set. room is the measured light.
float4 lampBlocked(float3 position,float3 normal,uint kind,uint tile,float3 room) {
    if (!lampCount || lampStrength<=0.f || !kind || kind>7u ||
        any(position<lampLower) || any(position>lampUpper)) return 0.f;
    uint2 at=min(uint2(15u,14u),uint2((position.xz-lampOrigin)*lampInvStep));
    uint gridIndex=at.y*16u+at.x;
    uint candidates=lampGrid[gridIndex>>2][gridIndex&3u];
    // Weather, season and the sky are not known here. What the lamps leave of
    // the measured light is the most a window can have given, so with all lamps
    // on its share is small. People and things without a measurement keep theirs.
    lampPaneShare=0.f;
    [branch] if (lampWindows!=0u) {
        float2 sums=0.f;
        lampDay=1.f;
        uint rest=candidates;
        [loop] while (rest) {
            const uint k=firstbitlow(rest);
            rest&=rest-1u;
            const float light=lampY(lampLight(lampList[k],position,normal));
            if (lampPane(lampList[k])) sums.y+=light; else sums.x+=light;
        }
        const float known=lampY(room);
        lampDay=known>0.f && sums.y>0.f?saturate((known-lampAmbient-sums.x)/sums.y):0.f;
    }
    // The four strongest lamps of this cell in order, and the fifth one.
    float3 light[4]={(float3)0,(float3)0,(float3)0,(float3)0};
    float4 level=0.f;
    uint4 which=0u;
    float fifth=0.f,total=0.f;
    [loop] while (candidates) {
        uint i=firstbitlow(candidates);
        candidates&=candidates-1u;
        float3 value=lampLight(lampList[i],position,normal);
        float y=lampY(value);
        [branch] if (y<=0.f) continue;
        total+=y;
        if (y<=level.w) {fifth=max(fifth,y);continue;}
        fifth=max(fifth,level.w);
        uint slot=y>level.x?0u:y>level.y?1u:y>level.z?2u:3u;
        if (slot<3u) {light[3]=light[2];level.w=level.z;which.w=which.z;}
        if (slot<2u) {light[2]=light[1];level.z=level.y;which.z=which.y;}
        if (slot<1u) {light[1]=light[0];level.y=level.x;which.y=which.x;}
        // Constant indices keep the list in registers.
        if (slot==0u) {light[0]=value;level.x=y;which.x=i;}
        else if (slot==1u) {light[1]=value;level.y=y;which.y=i;}
        else if (slot==2u) {light[2]=value;level.z=y;which.z=i;}
        else {light[3]=value;level.w=y;which.w=i;}
    }
    [branch] if (total<=0.f) return 0.f;
    // lampLoss never takes more than the measured light, so the shares of all
    // lamps add up to one at most. That also limits the rays, to seven.
    float whole=max(lampY(room),lampAmbient+total);
    float3 blocked=0.f;
    float spreads=0.f;
    [loop] for (uint j=0u;j<4u;++j) {
        float share=level[j]/whole;
        // Weights reach zero before a lamp leaves the list or loses its rays.
        float weight=smoothstep(.012f,.035f,share);
        if (fifth>0.f) weight*=smoothstep(fifth,fifth*1.25f,level[j]);
        [branch] if (weight<=0.f) continue;
        // One main lamp needs a fine penumbra, several share the same budget.
        uint rays=share>.50f?lampRays:share>.36f?2u:1u;
        float part;
        [branch] if (lampWindows!=0u && lampPane(lampList[which[j]])) {
            part=weight*lampShaded(lampList[which[j]],which[j],position,normal,kind,tile,share>.36f?rays:share>.18f?2u:1u);
            lampPaneShare+=lampY(light[j])*part;
        } else part=weight*lampHidden(lampList[which[j]],which[j],position,normal,kind,tile,rays);
        blocked+=light[j]*part;
        spreads+=weight*level[j]*lampSpread;
    }
    lampSpread=spreads;
    lampPaneShare=saturate(lampPaneShare/max(1.e-6f,lampY(blocked)));
    return float4(blocked,total);
}

uint lampTile(uint2 p) {
    // Ordered 4x4 pattern: neighbors take distant parts of the spiral.
    static const uint order[16]={0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};
    // The places change with the frame only where DLAA averages the frames.
    if (any(jitter!=0.f)) return (order[(p.y&3u)*4u+(p.x&3u)]+(frameNumber&7u)*7u)&15u;
    return order[(p.y&3u)*4u+(p.x&3u)];
}

// The measured room light of this very surface. The replay that writes it
// leaves its depth in materialTex. People and other objects without a replay
// would find the light of the wall behind them.
float3 lampRoomLight(uint2 pixel,float w) {
    if ((hasMaterial&257u)!=257u || w<=0.f) return 0.f;
    float2 stamp=materialTex[pixel].ba;
    uint packed=(uint(round(stamp.y*255.f))<<8u)|uint(round(stamp.x*255.f));
    float drawn=exp2(float(packed&8191u)/512.f-6.f);
    return abs(w-drawn)>max(.002f,w*.0017f)?0.f:roomTex[pixel];
}

[numthreads(8,8,1)]
void traceLamps(uint2 p:SV_DispatchThreadID) {
    if (any(p>=lobeSize(0u))) return;
    float4 result=0.f;
    float4 plane=planeMap[p];
    uint kind=metaKind(effectMap[p].a);
    [branch] if (plane.w>0.f && kind && kind<=7u) {
        uint2 pixel=samplePixel(p);
        float w=cameraW(depthTex[pixel]);
        float3 n=unpackNormal(plane.xy);
        float3 position=eye+rayVector(pixel)*w+n*(bias+.0004f*w);
        [branch] if (w>0.f) {
            result=lampBlocked(position,n,kind,lampTile(p),lampRoomLight(pixel,w));
            // lampLoss uses one share for all channels, so the brightness is enough.
            const float hidden=lampY(result.rgb);
            // Trace cells across the penumbra, on the axis which the view shortens.
            const float cells=.5f*float(height)*length(projectionY)/(w*float(stepSize))*
                sqrt(abs(dot(n,normalize(rayVector(pixel)))));
            result.rgb=float3(hidden,lampSpread*cells,lampWindows!=0u?lampPaneShare:0.f);
        }
    }
    lampRaw[p]=result;
}

struct LampCell {float3 normal; float offset; float4 light; float w;};
groupshared LampCell lampCells[196];
groupshared uint lampAny;

[numthreads(8,8,1)]
void filterLamps(uint2 p:SV_DispatchThreadID,uint2 group:SV_GroupID,uint lane:SV_GroupIndex) {
    const int2 first=int2(group*8u)-3;
    if (lane==0u) lampAny=0u;
    GroupMemoryBarrierWithGroupSync();
    uint seen=0u;
    [loop] for (uint entry=lane;entry<196u;entry+=64u) {
        int2 q=first+int2(entry%14u,entry/14u);
        LampCell c=(LampCell)0;
        [branch] if (all(q>=0) && all(uint2(max(q,0))<lobeSize(0u))) {
            c.light=lampRaw[q];
            float4 k=planeMap[q];
            [branch] if (k.w>0.f && c.light.a>0.f) {
                c.normal=unpackNormal(k.xy);
                c.offset=dot(c.normal,rayVector(samplePixel(uint2(q)))*k.w);
                c.w=k.w;
                if (any(c.light.rgb>0.f)) seen=1u;
            }
        }
        lampCells[entry]=c;
    }
    if (seen!=0u) InterlockedOr(lampAny,1u);
    GroupMemoryBarrierWithGroupSync();
    if (any(p>=lobeSize(0u))) return;
    int2 own=int2(p)-first;
    LampCell middle=lampCells[own.y*14+own.x];
    float4 result=float4(0.f,0.f,0.f,middle.light.a);
    [branch] if (lampAny!=0u && middle.w>0.f) {
        float3 rel=rayVector(samplePixel(p))*middle.w;
        float slack=1.f/(.02f+.006f*middle.w);
        float sum=0.f,panes=0.f;
        float total=0.f;
        // A sharp shadow gets a narrow filter, a soft one the whole 4x4 set.
        float2 near=0.f;
        [loop] for (int k=0;k<49;++k) {
            const int2 d=int2(k%7,k/7)-3;
            const LampCell c=lampCells[(own.y+d.y)*14+own.x+d.x];
            // The soft shadow of another surface says nothing about this one.
            if (c.w<=0.f || dot(middle.normal,c.normal)<.65f || abs(c.offset-dot(c.normal,rel))*slack>1.f) continue;
            near+=float((4-abs(d.x))*(4-abs(d.y)))*c.light.xy;
        }
        // Without jitter no later frame fills in the missing places of the set.
        const float reach=any(jitter!=0.f)?clamp(.25f*near.y/max(1.e-6f,near.x)+1.f,1.f,4.f):4.f;
        // Cells four steps apart are the same place of the 4x4 set. The weights
        // of the widest tent add up to 4, so every sample counts exactly once.
        [branch] if (near.x>0.f) [loop] for (int i=0;i<49;++i) {
            int2 d=int2(i%7,i/7)-3;
            LampCell c=lampCells[(own.y+d.y)*14+own.x+d.x];
            if (c.w<=0.f) continue;
            float weight=max(0.f,reach-float(abs(d.x)))*max(0.f,reach-float(abs(d.y)));
            // The sides of a round column join up, those of a box do not.
            weight*=smoothstep(.45f,.85f,dot(middle.normal,c.normal));
            weight*=saturate(1.5f-abs(c.offset-dot(c.normal,rel))*slack);
            sum+=weight*c.light.r;
            panes+=weight*c.light.r*c.light.b;
            total+=weight*c.light.a;
        }
        // A ratio of sums. Facing and distance of the donors cancel out.
        result.rgb=total>0.f?sum*(middle.light.a/total):near.x>0.f?middle.light.r:0.f;
        if (lampWindows!=0u) result.b=sum>0.f?panes/sum:0.f;
    }
    lampSoft[p]=result;
}

// Set by the composition where a flame of a hearth is in front, see glowVeil.
static float lampFlame=0.f;

// No surface returns more light than falls on it. What is brighter than the
// measured light has a flame or another glow drawn in front, and a shadow on
// the surface behind takes nothing from that. 1 for a plain surface.
float lampBare(float light,float shown) {
    return 1.f-.85f*smoothstep(.8f,1.6f,shown/max(light,1.e-4f));
}

// The part of this pixel's light that a lamp shadow takes away, 0..1.
// stock is the visibility already in the picture (SSAO, contact rays), shown
// the brightest channel of the picture itself.
float lampLoss(uint2 p,float w,float4 lamps,uint kind,float sun,float stock,float shown) {
    float pane=0.f;
    [branch] if (lampWindows!=0u) {pane=saturate(lamps.b);lamps.b=lamps.r;}
    float blocked=lampY(lamps.rgb);
    [branch] if (lamps.a<=1.e-5f || blocked<=1.e-5f) return 0.f;
    float y=lampY(lampRoomLight(p,w));
    // By day the sky fills a room, a lamp that is on adds little to it. The
    // measured light already holds the sky, so there the share below is small
    // on its own.
    const float byDay=y>0.f?.8f:.4f;
    float3 loss=lamps.rgb;
    float gain=1.f-lampBounce;
    [branch] if (y>0.f) {
        // Never more than the light map holds above the light of the room
        // itself. A place that is dark already keeps what it has.
        loss*=min(1.f,max(0.f,y-lampAmbient)/lamps.a);
        [branch] if (lampFlame>0.f) gain*=lerp(1.f,lampBare(y+y*sun/max(.004f,1.f-sun),shown),lampFlame);
    } else {
        // A surface returns no more light than it gets. A flame or a spot of
        // another light is brighter than the lamps alone could make it.
        y=max(lampAmbient+lamps.a,shown);
        [branch] if (lampFlame>0.f) gain*=lerp(1.f,lampBare(lampAmbient+lamps.a,shown),lampFlame);
        // Nobody knows how much the sky adds here by day.
        gain*=.75f*saturate(lampNight);
    }
    if (kind==6u) gain*=.55f;
    gain*=lerp(byDay,1.f,max(saturate(lampNight),pane));
    // SSAO has dimmed this light once. Take the darker of the two instead of
    // their product.
    float hidden=min(1.f,blocked/lamps.a);
    float open=min(1.f,(1.f-hidden)/max(.3f,stock));
    loss*=(1.f-open)/max(hidden,1.e-4f);
    float direct=y*sun/max(.004f,1.f-sun);
    // One share for all three channels. The game mixes the colour of a lamp in
    // its own way, and a red lamp must not leave a teal floor behind.
    float part=lampY(loss)/max(y+direct,1.e-4f);
    return min(lampStrength*gain*part,.93f);
}
