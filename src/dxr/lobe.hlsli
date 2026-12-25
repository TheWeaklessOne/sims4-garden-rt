// Receiver-space image of the reflected scene for surfaces with a wide lobe.
// One mirror ray per cell gives a sharp picture of the room. On satin wood
// that picture must dissolve with the distance between the receiver and the
// reflected object. For a planar receiver every neighboring mirror ray looks
// at the same virtual scene, so the cone of one pixel is a disc of radius
// width*t/(primary+t) around it on the screen. It vanishes at the contact.
//
// The disc is read from a small pyramid of premultiplied ray colors. Each
// texel holds a single receiver plane, never an average of floor and chair.
RWTexture2D<float4> cellMap : register(u6);   // packed range and donor cap in alpha
RWTexture2D<float4> lobeColor : register(u8); // atlas of levels 1..7
RWTexture2D<float4> lobePlane : register(u9); // oct normal, plane offset from the eye, packLobe
cbuffer LobePass : register(b2) { uint lobeLevel; };

// Integers below 2048 are exact in FP16. Seven bits of log2 distance over
// [2^-6,2^5) in steps of 6%, four bits for a fraction.
static const float missCode=127.f; // a ray without a hit, a real distance ends one code below
float packRange(float t,float fraction) {
    float code=t>=missRange?missCode:round(clamp((log2(max(t,1.e-4f))+6.f)*(127.f/11.f),0.f,missCode-1.f));
    return code*16.f+floor(saturate(fraction)*15.f+.001f);
}
float rangeCode(float value) {return floor(value*(1.f/16.f));}
float rangeOf(float code) {return exp2(code*(11.f/127.f)-6.f);}
float fractionOf(float value) {return (value-16.f*rangeCode(value))*(1.f/15.f);}
// Range, coverage and the share of the rays that have hit something, 7+4+4
// bits of a normal FP16 number. The share is kept as its root, small ones count.
float packLobe(float code,float cover,float hits) {
    const uint n=(uint(code)<<8u)|(uint(round(clamp(cover*15.f,1.f,15.f)))<<4u)|uint(round(sqrt(saturate(hits))*15.f));
    return f16tof32(((n&0x3fffu)+1024u)|((n>>14u)<<15u));
}

uint lobeDepth() {return stepSize==1u?7u:6u;}
uint2 lobeSize(uint level) {
    uint2 grid=(uint2(width,height)+stepSize-1u)/stepSize;
    return (grid+(1u<<level)-1u)>>level;
}
uint2 lobeOrigin(uint level) {
    uint2 at=0;
    if (level>=2u) {
        at.x=lobeSize(1u).x;
        [loop] for (uint k=2u;k<level;++k) at.y+=lobeSize(k).y;
    }
    return at;
}

struct LobeCell {
    float4 value;  // the caller reads lobeColor for the levels above zero
    float3 normal;
    float offset;
    float range;   // log code, averages in this domain
    float cover;
    float hits;    // share of the cover that has a distance at all
};

LobeCell readLobe(uint level,uint2 origin,uint2 p) {
    LobeCell c=(LobeCell)0;
    if (level==0u) {
        float4 k=planeMap[p];
        // Hydro keeps its own encoding behind a negative plane depth.
        [branch] if (k.w<=0.f) return c;
        float4 ray=specMap[p];
        [branch] if (ray.a<-1.5f && ray.a>-2.5f) return c;
        float code=cellMap[p].a;
        ray.a=ray.a<-2.5f?0.f:abs(ray.a);
        c.value=ray*max(1.f/15.f,fractionOf(code));
        c.normal=unpackNormal(k.xy);
        c.offset=dot(c.normal,rayVector(samplePixel(p))*k.w);
        c.range=rangeCode(code);
        c.cover=1.f;
        c.hits=c.range<missCode?1.f:0.f;
        return c;
    }
    float4 k=lobePlane[origin+p];
    [branch] if (k.w==0.f) return c;
    const uint bits=f32tof16(k.w),n=((bits&0x7fffu)-1024u)|((bits>>15u)<<14u);
    c.cover=float((n>>4u)&15u)*(1.f/15.f);
    c.hits=float(n&15u)*(1.f/15.f);
    c.hits*=c.hits;
    c.normal=unpackNormal(k.xy);
    c.offset=k.z;
    c.range=float(n>>8u);
    return c;
}

// A ray that starts next to the edge of a slab finds it a few centimetres away,
// and with the jitter it does so in one frame out of four. Alone among hundreds
// that look at the sky it must not give them its distance. One in seven does.
// From half a meter on it is a real object, a small sign far away has few rays.
float evidence(LobeCell c) {
    return c.range<missCode ? max(smoothstep(0.f,.15f,c.hits),smoothstep(.15f,.5f,rangeOf(c.range))) : 0.f;
}

bool samePlane(float3 na,float a,float3 nb,float b) {
    // FP16 depth and offsets. A rug edge may share incident light with the
    // floor below it, a step or a skirting board may not.
    return dot(na,nb)>.985f && abs(a-b)<.015f+.004f*abs(a);
}

[numthreads(8,8,1)]
void reduceLobe(uint2 p:SV_DispatchThreadID) {
    if (any(p>=lobeSize(lobeLevel))) return;
    uint below=lobeLevel-1u;
    uint2 size=lobeSize(below),source=lobeOrigin(below);
    LobeCell taps[4];
    uint i,j;
    [unroll] for (i=0;i<4;++i) {
        uint2 q=2u*p+uint2(i&1u,i>>1u);
        taps[i]=(LobeCell)0;
        [branch] if (all(q<size)) {
            taps[i]=readLobe(below,source,q);
            if (below!=0u) taps[i].value=lobeColor[source+q];
        }
    }
    // Keep the plane that explains most of this texel.
    uint best=0;
    float support=0;
    [unroll] for (i=0;i<4;++i) {
        float sum=0;
        [unroll] for (j=0;j<4;++j)
            if (taps[i].cover>0.f && taps[j].cover>0.f &&
                samePlane(taps[i].normal,taps[i].offset,taps[j].normal,taps[j].offset)) sum+=taps[j].cover;
        if (sum>support+.01f) {support=sum;best=i;}
    }
    float4 value=0,plane=0;
    if (support>0.f) {
        LobeCell main=taps[best];
        float range=0,hits=0,known=0;
        [unroll] for (i=0;i<4;++i)
            if (taps[i].cover>0.f && samePlane(main.normal,main.offset,taps[i].normal,taps[i].offset)) {
                value+=taps[i].cover*taps[i].value;
                // A gap has no distance of its own. It takes that of the hits.
                // The distance belongs to the light. A dark wall behind a bright
                // column lent it its own width before, more or less of it with
                // every texel the column moved over, and the glow was breathing.
                const float found=taps[i].cover*taps[i].hits;
                const float lit=found*(.02f+max(taps[i].value.r,max(taps[i].value.g,taps[i].value.b)));
                range+=lit*taps[i].range;known+=lit;hits+=found;
            }
        value/=support;
        plane=float4(packNormal(main.normal),main.offset,
                     packLobe(hits>0.f?round(range/known):missCode,support*.25f,hits/support));
    }
    uint2 target=lobeOrigin(lobeLevel)+p;
    lobeColor[target]=value;
    lobePlane[target]=plane;
}

// Radius at half of the maximum, in trace cells.
float lobeRadius(float widthOfLobe,float primary,float t) {
    float scale=.5f*float(height)*length(projectionY)/float(stepSize);
    return min(scale*widthOfLobe*t/max(.01f,primary+t),stepSize==1u?110.f:60.f);
}
float lobeShare(float radius) {return smoothstep(.8f,2.f,radius);}
// The texels of a gather enter and leave softly. With a hard end they would
// still have a part of the full weight there and draw blocks.

// Two neighbors on the outline of a reflected column look at different
// distances. If each took its own disc, the outline would stay hard inside its
// own glow. Discs of similar size share one that follows the mean distance of
// the surroundings. A disc below half of that mean is a contact and stays as it
// is. Pulling it up as well made the first half meter above a floor twice as soft.
// A miss beside a near object has no picture to blur and gives way sooner.
float evenRadius(uint2 p,float4 k,float widthOfLobe,float primary,float radius) {
    float3 n=unpackNormal(k.xy);
    float offset=dot(n,rayVector(samplePixel(p))*k.w);
    uint level=stepSize==1u?5u:4u; // 32 pixels
    uint2 size=lobeSize(level),origin=lobeOrigin(level);
    float2 at=(float2(p)+.5f)/float(1u<<level)-.5f;
    int2 base=int2(floor(at));
    float2 t=at-float2(base);
    float code=0,total=0;
    [unroll] for (int i=0;i<4;++i) {
        int2 d=int2(i&1,i>>1),q=base+d;
        if (any(q<0) || any(uint2(q)>=size)) continue;
        LobeCell c=readLobe(level,origin,uint2(q));
        if (c.cover<=0.f || !samePlane(n,offset,c.normal,c.offset)) continue;
        float weight=c.cover*(d.x?t.x:1.f-t.x)*(d.y?t.y:1.f-t.y);
        // Nothing has no distance. It counts only where hardly anything else is.
        const float known=evidence(c),none=.1f*(1.f-known);
        code+=weight*(known*c.range+none*missCode);
        total+=weight*(known+none);
    }
    if (total<1.e-4f) return radius;
    float mean=lobeRadius(widthOfLobe,primary,rangeOf(code/total));
    float ratio=radius/max(1.e-4f,mean);
    return mean*(ratio<1.f?lerp(ratio,1.f,smoothstep(.45f,.8f,ratio)):max(1.f,ratio*.35f));
}

// The rays that miss all colored geometry are a part of the same cone.
// Their weight stays in the total and the stock surface shows through.
float4 gatherLobe(uint2 p,float4 k,float widthOfLobe,float primary,float radius) {
    float3 n=unpackNormal(k.xy);
    float offset=dot(n,rayVector(samplePixel(p))*k.w);
    // Two texels or more to a radius. With one, a texel as large as the disc
    // took a narrow column in whole or in halves and gave all of it to the plane
    // that has the most of the texel. The glow of a column next to a seam in the
    // floor changed its width by 40 percent each 64 pixels.
    float lod=clamp(log2(radius/1.88f),0.f,float(lobeDepth()));
    uint first=min(uint(lod),lobeDepth()-1u);
    // Eight texels across resolve the disc up to 1.5 times the base size.
    // Only blend the next level in where the first one runs out of support.
    float blend=saturate((lod-float(first)-.55f)*(1.f/.45f));
    float4 center=specMap[p];
    center.a=center.a<-2.5f?0.f:abs(center.a);
    float4 sum=center*max(1.f/15.f,fractionOf(cellMap[p].a))*1.e-3f;
    float total=1.e-3f;
    [loop] for (uint j=0;j<2u;++j) {
        uint level=first+j;
        float share=j==0u?1.f-blend:blend;
        [branch] if (share<=0.f) continue;
        float texel=float(1u<<level);
        uint2 size=lobeSize(level),origin=lobeOrigin(level);
        int2 base=int2(floor((float2(p)+.5f)/texel-.5f))-3;
        [loop] for (int i=0;i<64;++i) {
            int2 q=base+int2(i&7,i>>3);
            float2 away=(float2(q)+.5f)*texel-(float2(p)+.5f);
            const float ending=saturate(4.f-length(away)/texel);
            if (ending<=0.f || any(q<0) || any(uint2(q)>=size)) continue;
            LobeCell c=readLobe(level,origin,uint2(q));
            if (c.cover<=0.f || !samePlane(n,offset,c.normal,c.offset)) continue;
            // A close object keeps its own sharp outline in front of a
            // blurred wall. Neither side of the edge may widen the other.
            float own=min(radius,lobeRadius(widthOfLobe,primary,rangeOf(lerp(missCode,c.range,evidence(c)))));
            float reach=max(own,.6f*texel);
            // A disc smaller than its texel covers only a part of it. Without
            // this factor a far wall next to a chair leg would collect the
            // leg from a whole coarse texel, right at the contact line.
            float weight=share*c.cover*min(1.f,own*own/(reach*reach))*exp2(-dot(away,away)/(reach*reach))*ending;
            sum+=weight*(level!=0u?lobeColor[origin+uint2(q)]:c.value);
            total+=weight;
        }
    }
    // The caller applies the donor cap of this receiver again.
    return sum/(total*max(1.f/15.f,fractionOf(cellMap[p].a)));
}

// Wet asphalt and stone. The tilt of a facet moves the mirrored image along the
// plane of incidence by 1/cos times the shift across it, which draws a light
// out into a streak towards the viewer. The streak follows the image of the
// surface normal on the screen. Same planes, ranges and energy as above.
float streakLength(float3 n,float3 d) {return clamp(1.f/max(.05f,abs(dot(n,d))),1.f,3.5f);}
float4 gatherStreak(uint2 p,float4 k,float widthOfLobe,float primary,float radius,float stretch) {
    float3 n=unpackNormal(k.xy);
    float3 ray=rayVector(samplePixel(p));
    float offset=dot(n,ray*k.w);
    float2 at=float2(dot(ray,projectionX),dot(ray,projectionY));
    float nw=dot(n,projectionW);
    float2 axis=(float2(dot(n,projectionX),dot(n,projectionY))-at*nw)*float2(float(width),-float(height));
    // Rows are gathered from top to bottom. A floor seen from above always
    // has a steep axis, a rolled camera falls back to the vertical one.
    axis*=axis.y<0.f?-1.f:1.f;
    axis=abs(axis.x)<=axis.y ? axis*rsqrt(max(1.e-12f,dot(axis,axis))) : float2(0,1);
    float slope=axis.x/axis.y;
    float lod=clamp(log2(radius),0.f,float(lobeDepth()));
    uint first=min(uint(lod),lobeDepth()-1u);
    float blend=saturate((lod-float(first)-.55f)*(1.f/.45f));
    float4 center=specMap[p];
    center.a=center.a<-2.5f?0.f:abs(center.a);
    float4 sum=center*max(1.f/15.f,fractionOf(cellMap[p].a))*1.e-3f;
    float total=1.e-3f;
    [loop] for (uint j=0;j<2u;++j) {
        uint level=first+j;
        float share=j==0u?1.f-blend:blend;
        [branch] if (share<=0.f) continue;
        float texel=float(1u<<level);
        uint2 size=lobeSize(level),origin=lobeOrigin(level);
        float2 middle=(float2(p)+.5f)/texel-.5f;
        // The long axis ends softly as well. The end follows the
        // length without steps, whole rows would jump with the angle of view.
        float ends=2.25f*stretch+1.f;
        int rows=int(ceil(ends));
        int top=int(floor(middle.y))-rows+1;
        [loop] for (int y=0;y<2*rows;++y) {
            int row=top+y;
            float column=middle.x+slope*(float(row)-middle.y);
            float rowEnd=saturate(ends-abs(float(row)-middle.y));
            int left=int(floor(column))-2;
            [loop] for (int x=0;x<6;++x) {
                int2 q=int2(left+x,row);
                if (any(q<0) || any(uint2(q)>=size)) continue;
                LobeCell c=readLobe(level,origin,uint2(q));
                if (c.cover<=0.f || !samePlane(n,offset,c.normal,c.offset)) continue;
                float2 away=(float2(q)+.5f)*texel-(float2(p)+.5f);
                float along=dot(away,axis);
                float own=min(radius,lobeRadius(widthOfLobe,primary,rangeOf(lerp(missCode,c.range,evidence(c)))));
                float reach=max(own,.6f*texel);
                // The long axis may be resolved where the short one is not.
                float span=max(own*stretch,.6f*texel);
                float distance2=(dot(away,away)-along*along)/(reach*reach)+along*along/(span*span);
                float weight=share*c.cover*min(1.f,own*own*stretch/(reach*span))*exp2(-distance2)*
                    rowEnd*saturate(3.f-abs(float(q.x)-column));
                sum+=weight*(level!=0u?lobeColor[origin+uint2(q)]:c.value);
                total+=weight;
            }
        }
    }
    return sum/(total*max(1.f/15.f,fractionOf(cellMap[p].a)));
}

float cellRadius(uint2 p,float4 k,float widthOfLobe,out float primary) {
    primary=k.w*length(rayVector(samplePixel(p)));
    return lobeRadius(widthOfLobe,primary,rangeOf(rangeCode(cellMap[p].a)));
}

[numthreads(8,8,1)]
void resolveLobe(uint2 p:SV_DispatchThreadID) {
    if (any(p>=lobeSize(0u))) return;
    float4 value=readSpec(int2(p));
    [branch] if (value.a>=0.f) {
        float4 k=planeMap[p];
        float code=effectMap[p].a;
        float widthOfLobe=k.w>0.f?receiverWidth(metaKind(code),metaGloss(code)):0.f;
        // The resolve pass must tell a surface without color from a miss.
        bool unknown=k.w>0.f && specMap[p].a<-2.5f;
        [branch] if (widthOfLobe>0.f) {
            float primary;
            float radius=cellRadius(p,k,widthOfLobe,primary);
            radius=evenRadius(p,k,widthOfLobe,primary,radius);
            float stretch=metaKind(code)==7u && abs(unpackNormal(k.xy).y)>.8f ?
                streakLength(unpackNormal(k.xy),normalize(rayVector(samplePixel(p)))) : 1.f;
            float share=lobeShare(radius*stretch);
            [branch] if (share>0.f) {
                value=lerp(value,stretch>1.f?gatherStreak(p,k,widthOfLobe,primary,radius,stretch):
                                 gatherLobe(p,k,widthOfLobe,primary,radius),share);
                unknown=false;
            }
        }
        if (unknown) value=float4(0,0,0,-.5f);
    }
    lobeMap[p]=value;
}
