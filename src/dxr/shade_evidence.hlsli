// Temporal confidence is not normalized away with the color interpolation.
// A lone observation decays smoothly to zero over the configured interval.
float4 evidence(Probe tap,float3 delta,inout uint youngest,inout float disputed) {
    uint age=centerAge(tap.stamp,frameNumber);
    if (tap.rgb.x<0) return 0;
    float support=1.f/(.04f+dot(delta,delta));
    float persistence=probePersistence(age,history);
    disputed+=support*(1.f-persistence)*float((tap.stamp>>16)&31u)*(1.f/31.f);
    if (age>=history) return 0;
    youngest=min(youngest,age);
    return float4(tap.rgb,1.f)*(support*persistence);
}

bool outsideView(float3 pointOnRay) {
    float3 v=pointOnRay-eye;
    float z=dot(v,projectionW);
    float2 extent=abs(float2(dot(v,projectionX),dot(v,projectionY)));
    return z<-.02f || (z>.01f && any(extent>z*(1.f+64.f/float2(width,height))));
}

// 1 well inside the picture, 0 at its border and beyond. The endpoint of a
// ray loses its raster color there from one pixel to the next. Hand over to
// the remembered color across a band of 4% of the height instead.
float insideBorder(float3 pointOnRay) {
    float3 v=pointOnRay-eye;
    float z=dot(v,projectionW);
    if (z<=.01f) return 0.f;
    float2 size=float2(width,height);
    float2 pix=(float2(dot(v,projectionX),dot(v,projectionY))/z*float2(.5f,-.5f)+.5f)*size+jitter;
    float2 room=min(pix,size-pix);
    return smoothstep(0.f,clamp(.04f*float(height),4.f,96.f),min(room.x,room.y));
}

// Current raster color, remembered triangle color, and off-screen estimates
// carry distinct confidence. Both GI and glossy rays consume that confidence.
// A restored cutaway can only borrow diffuse color from a real wall donor.
// leaving is true for a point beyond the border or on its way out. A point
// hidden behind an object inside the picture gets no spatial estimate.
uint rememberedRadiance(Hit h,bool leaving,out float3 color,out float confidence,
                        float clipSupport,out float coarse) {
    coarse=0;
    uint id=h.id;
    uint kind=faces[id].kind;
    bool restored=kind==9;
    color=0;
    confidence=0;
    if (id>=staticCount || kind==6 || kind==8) return 0;
    if (kind==4u && tags[min(id,staticCount-1u)]==0x104u) return 0;
    if (restored) {
        uint donor=tags[min(id,staticCount-1u)]>>8;
        if (!donor || donor>staticCount) return 0;
        id=donor-1;
        if (faces[id].kind!=2) return 0;
        kind=2;
    }
    float persistence=0;
    if (history) {
        Face f=faces[id];
        float3 lambda=restored?float3(1.f/3.f,1.f/3.f,1.f/3.f):float3(1-h.bary.x-h.bary.y,h.bary);
        uint youngest=0xffffffffu;
        float disputed=0.f;
        float4 taps=evidence(f.center,lambda-1.f/3.f,youngest,disputed);
        taps+=evidence(f.a,lambda-float3(.8f,.1f,.1f),youngest,disputed);
        taps+=evidence(f.b,lambda-float3(.1f,.8f,.1f),youngest,disputed);
        taps+=evidence(f.c,lambda-float3(.1f,.1f,.8f),youngest,disputed);
        if (taps.w>0.f) {
            color=taps.rgb/taps.w;
            persistence=min(probePersistence(youngest,history),taps.w/(taps.w+disputed))*memoryTrust(f);
            // The neighboring real wall is not the cutaway triangle itself.
            // Keep its lower spatial confidence even if a probe is fresh.
            confidence=restored ? .65f*persistence :
                min(persistence,1.f-returnLoss(f.center.stamp,f.center.rgb.x));
            if (persistence>=.999f || (kind!=1 && kind!=2)) return 2;
        } else if (!restored && f.center.rgb.x<=-2.f && f.center.stamp==frameNumber && leaving) {
            color=float3(-2.f-f.center.rgb.x,f.center.rgb.yz);
            persistence=memoryTrust(f);
            confidence=.65f*persistence;
            // The spatial average below hands over to it as its trust grows.
            if (persistence>=.999f || (kind!=1 && kind!=2)) return 2;
        }
    }

    // Some original wall/floor shaders can shade a point before clipping.
    // Fade into this spatial average as a measured sample gets old. Never
    // use an unrelated color through the cutaway opening itself.
    if ((kind==1 || kind==2) && (restored || leaving)) {
        uint rgb=tags[min(id,staticCount-1u)]>>8;
        if (rgb!=0u) {
            float3 fallback=incoming(float3(rgb&255u,(rgb>>8)&255u,rgb>>16)*(1.f/255.f));
            float support=clipSupport*(1.f-persistence);
            color=(color*confidence+fallback*support)/max(1.e-6f,confidence+support);
            confidence+=support;
            coarse=support;
            return persistence>0.f?2u:3u;
        }
    }
    return confidence>0.f?2u:0u;
}

uint resolveRadiance(Hit h,float3 pointOnRay,out float3 color,out float confidence,
                     float clipSupport,out float coarse) {
    coarse=0;
    uint id=h.id;
    uint kind=faces[id].kind;
    float inside=insideBorder(pointOnRay);
    if (kind==9 || !observed(pointOnRay,color,faces[id].normal,kind))
        return rememberedRadiance(h,inside<=0.f,color,confidence,clipSupport,coarse);
    confidence=history && id<staticCount ?
        1.f-returnLoss(faces[id].center.stamp,faces[id].center.rgb.x) : 1.f;
    [branch] if (inside<1.f) {
        float3 memory;
        float trust,donor;
        rememberedRadiance(h,true,memory,trust,clipSupport,donor);
        // Mix premultiplied. At equal confidence the weight stays the same
        // and only the color moves, without memory the ray fades out.
        float now=confidence*inside,then=trust*(1.f-inside);
        color=(color*now+memory*then)/max(1.e-6f,now+then);
        confidence=now+then;
        coarse=donor*(1.f-inside);
    }
    return 1;
}

uint probeRadiance(Hit h,float3 pointOnRay,out float3 color,out float confidence,float clipSupport) {
    float unused;
    return resolveRadiance(h,pointOnRay,color,confidence,clipSupport,unused);
}

uint radiance(Hit h,float3 pointOnRay,out float3 color,out float confidence) {
    return probeRadiance(h,pointOnRay,color,confidence,.46f);
}

// A finite cone on the *hit* plane, in addition to the receiver-space
// reconstruction filter. No frame-dependent jitter or extra visibility rays.
// Only use current samples near this plane. A screen edge and an intervening
// actor can never become an arbitrary border texel in the reflected image.
float3 glossyFootprint(float3 position,Hit h,float spread,float3 center) {
    float3 v=position-eye;
    float w=dot(v,projectionW);
    float radiusPx=.5f*height*length(projectionY)*h.t*spread/max(.01f,w);
    if (radiusPx<1.f) return center;
    float2 xy=float2(dot(v,projectionX),dot(v,projectionY))/w*float2(.5f,-.5f)+.5f;
    int2 middle=int2(xy*float2(width,height)+jitter);
    float3 n=faces[h.id].normal;
    float3 baseRay=rayVector(uint2(middle));
    float3 dx=rayVector(uint2(middle)+uint2(1,0))-baseRay;
    float3 dy=rayVector(uint2(middle)+uint2(0,1))-baseRay;
    float pixelWidth=.5f*(abs(dot(dx,n))+abs(dot(dy,n)));
    float facing=dot(v,n)<0.f?-1.f:1.f;
    float nearField=1.f-smoothstep(24.f,32.f,w);
    float3 sum=center*2.f;
    float weight=2.f;
    int reach=int(clamp(round(radiusPx*.45f),1.f,6.f));
    static const int2 axes[4]={int2(1,0),int2(0,1),int2(-1,0),int2(0,-1)};
    [unroll] for (int i=0;i<4;i++) {
        int2 q=middle+axes[i]*reach;
        if (any(q<0) || any(q>=int2(width,height))) continue;
        float z=cameraW(depthTex[q]);
        if (z<=0 || abs(z-w)>w*.03f) continue;
        float ahead=facing*dot(n,v-rayVector(uint2(q))*z);
        if (abs(ahead)>max(.002f,relTol*w) ||
            (ahead-z*pixelWidth)*nearField>max(.0015f,.0002f*w) || layerCovers(uint2(q),z)) continue;
        sum+=incoming(original[q].rgb);
        weight+=1.f;
    }
    return lerp(center,sum/weight,smoothstep(1.f,4.f,radiusPx));
}
