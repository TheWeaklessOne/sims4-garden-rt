// Visibility of the sun in the shadow map of the game at another pixel, or -1
// if that pixel shows another surface. there = its place, relative to the eye.
float mapSun(int2 q,float3 relative,float3 normal,uint kind,float w,out float3 there) {
    there=0.f;
    if (any(q<0) || any(q>=int2(width,height))) return -1.f;
    const float4 m=materialTex[q];
    const uint code=uint(round(m.y*255.f))>>4u;
    const uint packed=(uint(round(m.w*255.f))<<8u)|uint(round(m.z*255.f));
    if (code>14u || (packed>>13u)!=kind) return -1.f;
    const float z=cameraW(depthTex[q]);
    if (z<=0.f || abs(exp2(float(packed&8191u)/512.f-6.f)-z)>max(.002f,.0017f*z)) return -1.f;
    there=rayVector(q)*z;
    return abs(dot(normal,relative-there))>max(.004f,.0012f*w)?-1.f:float(code)/14.f;
}

// The shadow map of the game has texels of up to several centimetres. Its edges
// get teeth which stand still in the world, so no antialiasing can remove them.
// This finds the edge on seven parallel lines and draws the straight line through
// them instead. Only the map is asked, so nothing can appear that it does not
// show. Rays are no judge here: some objects have no shadow in the game, and the
// frames of some windows are missing in the geometry. Where no straight line fits,
// as at a corner, the map stays.
// x = direct light of the sun over the light of the room, y = confidence.
struct EdgePlane {float3 relative,normal,side,up;uint kind;float w;};
int2 planePixel(float3 place) {
    const float w=max(.01f,dot(place,projectionW));
    return int2(floor((float2(dot(place,projectionX),dot(place,projectionY))/w*float2(.5f,-.5f)+.5f)*float2(width,height)+jitter));
}
float mapAt(EdgePlane e,float2 d) {
    float3 there;
    return mapSun(planePixel(e.relative+d.x*e.side+d.y*e.up),e.relative,e.normal,e.kind,e.w,there);
}
float2 stockEdge(uint2 cell,uint2 pixel,float3 position,float3 normal,uint kind,float pcf,float share) {
    const float amount=saturate(3.f*sunSoftening)*saturate(3.f*sunStrength);
    [branch] if (amount<=0.f || pcf<0.f || share<0.f || dot(normal,toSun)<.045f ||
        (hasMaterial&7u)!=7u || kind==6u || kind==8u) return 0.f;
    EdgePlane e;
    e.relative=position-eye;e.normal=normal;e.kind=kind;
    e.w=dot(e.relative,projectionW);
    e.side=normalize(cross(abs(normal.y)<.9f?float3(0,1,0):float3(1,0,0),normal));
    e.up=cross(normal,e.side);
    const float grain=2.f*max(.01f,e.w)/(float(height)*length(projectionY)); // metres per pixel
    const float pace=max(.011f,grain);
    float low=pcf,high=pcf,ratio=pcf>.05f?share/(max(.02f,1.f-share)*pcf):0.f;
    float2 slope=0.f;
    float seen=0.f;
    [loop] for (uint i=0u;i<8u;++i) {
        const float angle=.78539816f*float(i);
        const float2 d=float2(cos(angle),sin(angle));
        const float2 at=4.f*pace*((i&1u)?.55f:1.f)*d;
        const int2 q=planePixel(e.relative+at.x*e.side+at.y*e.up);
        float3 there;
        const float other=mapSun(q,e.relative,normal,kind,e.w,there);
        if (other<0.f) continue;
        seen+=1.f;
        slope+=(other-pcf)*d;
        low=min(low,other);
        if (other>high) {
            const float4 light=nativeTex[q];
            if (all(light.rg==0.f)) continue;
            high=other;ratio=light.b/(max(.02f,1.f-light.b)*other);
        }
    }
    const float steep=length(slope);
    [branch] if (high-low<.35f || high<.6f || ratio<=.02f || seen<6.f || steep<.2f) return 0.f;
    const float2 bright=slope/steep,along=float2(-bright.y,bright.x);
    const float turn=any(jitter!=0.f)?frac(.61803399f*float(frameNumber&7u))-.5f:0.f;
    const float middle=.5f*(low+high),space=3.f*pace;
    // Distance to the edge on every line, positive towards the light.
    float place[7];
    float start=0.f;
    [loop] for (uint k=0u;k<7u;++k) {
        const int row=int((k+1u)>>1u)*((k&1u)?1:-1); // 0 1 -1 2 -2 3 -3
        if (k==2u) start=place[0];
        else if (k>2u) start=place[k-2u];
        const float2 base=space*float(row)*along;
        float at=start+(k==0u?turn*pace:0.f);
        float value=mapAt(e,base+at*bright);
        if (value<0.f) return 0.f;
        const float way=value<middle?1.f:-1.f;
        bool found=false;
        const uint most=k==0u?5u:4u;
        [loop] for (uint j=0u;j<most && !found;++j) {
            const float next=mapAt(e,base+(at+way*pace)*bright);
            if (next<0.f) return 0.f;
            if ((next<middle)!=(way>0.f)) {
                found=true;
                // The map has a soft edge of its own, so the crossing lies between.
                at+=way*pace*saturate((middle-value)/(next-value));
            } else {at+=way*pace;value=next;}
        }
        if (!found) return 0.f;
        place[k]=at;
        if (k==0u) start=at;
    }
    const float mean=(place[0]+place[1]+place[2]+place[3]+place[4]+place[5]+place[6])/7.f;
    const float lean=(place[1]-place[2]+2.f*(place[3]-place[4])+3.f*(place[5]-place[6]))/28.f;
    float rest=0.f;
    [unroll] for (uint m=0u;m<7u;++m) {
        const float row=float((m+1u)>>1u)*((m&1u)?1.f:-1.f);
        rest=max(rest,abs(place[m]-mean-lean*row));
    }
    // Teeth lie on both sides of the line all along. At a bend the ends are on
    // one side and the middle is on the other.
    const float bend=abs(5.f*(place[5]+place[6])-3.f*(place[1]+place[2])-4.f*place[0])/14.f;
    const float straight=(1.f-smoothstep(2.5f*pace,4.f*pace,rest))*(1.f-smoothstep(0.8f*pace,1.5f*pace,bend))*
        (1.f-smoothstep(2.f*pace,3.f*pace,abs(place[0])));
    const float distance=mean*rsqrt(1.f+lean*lean/(space*space));
    const float open=lerp(low,high,saturate(.5f-distance/max(.010f,2.f*grain)));
    return float2(ratio*open,amount*straight*smoothstep(.35f,.6f,high-low));
}

// Input is the original stock PCF, sampled at the rasterized material.
// Resolve across a change in direct visibility on a *single* plane only.
// Never copy a neighbor's RGB onto the receiver. Its luminance only caps
// the local irradiance contrast we can explain with visibility.
float transitionGain(uint2 pixel,float3 position,float3 normal,float3 src,uint kind,
                     float pcf,float amplitude,float gloss,float sunFraction) {
    if (sunSoftening<=0 || sunStrength<=0 || sunAngle<=0 || pcf<0 ||
        dot(normal,toSun)<.045f || (hasMaterial&2u)==0) return 0;
    float3 relative=position-eye;
    float w=dot(relative,projectionW);
    float pixelsPerUnit=.5f*height*length(projectionY)/max(.01f,w);
    int radius=int(clamp(round(sunAngle*min(sunDistance,.65f)*pixelsPerUnit),1.f,7.f));
    const int2 taps[4]={int2(0,1),int2(0,-1),int2(-1,0),int2(1,0)};
    float3 luma=float3(.30f,.59f,.11f);
    float base=dot(src,luma);
    if (base<.0015f) return 0;
    float3 darkPosition=position;
    float low=pcf,total=0,supported=0,brightFraction=0;
    [unroll] for(int i=0;i<4;i++) {
        int2 q=int2(pixel)+taps[i]*radius;
        if (any(q<0)||any(q>=int2(width,height))) continue;
        float4 m=materialTex[q];
        uint code=uint(round(m.y*255.f));
        float other=float(code>>4u)/14.f;
        if (other>1 || abs(other-pcf)<.08f || abs(m.x-amplitude)>.09f ||
            abs(float(code&15u)/15.f-gloss)>.14f) continue;
        uint packed=(uint(round(m.w*255.f))<<8u)|uint(round(m.z*255.f));
        if ((packed>>13u)!=kind) continue;
        float zw=cameraW(depthTex[q]);
        if (zw<=0 || abs(exp2(float(packed&8191u)/512.f-6.f)-zw)>max(.002f,.0017f*zw)) continue;
        if (layerCovers(uint2(q),zw)) continue;
        float3 neighbor=rayVector(q)*zw;
        if (abs(dot(normal,relative-neighbor))>max(.004f,.0012f*w)) continue;
        float3 color=incoming(original[q].rgb);
        float otherY=dot(color,luma);
        float delta=otherY-base;
        // A white decal or silhouette edge alone is never a lighting boundary.
        if (delta*(other-pcf)<=0 || min(base,otherY)<.06f*max(base,otherY)) continue;
        float3 diff=src/max(.02f,base)-color/max(.02f,otherY);
        if(dot(diff,diff)>.45f)continue;
        if (sunFraction>=0 && delta>0) {
            float4 nativeSample=nativeTex[q];
            if (all(nativeSample.rg==0)) continue;
            brightFraction=max(brightFraction,nativeSample.b);
        }
        float response=delta/max(.055f,base);
        total+=clamp(response,-.75f,.90f)*abs(other-pcf);
        supported+=1.f;
        if(other<low){low=other;darkPosition=eye+neighbor;}
    }
    if (!supported || abs(total)<.001f) return 0;
    // The blocker distance on the darker side determines whether the
    // penumbra can physically reach this sample. Missing geometry is neutral.
    Hit blocker=closest(darkPosition+normal*bias,toSun,bias,min(12.f,2.f*sunDistance));
    if (blocker.t<5.f*bias) return 0;
    uint caster=faces[blocker.id].kind;
    if (caster==5 || caster==7 || caster==9) return 0;
    float spread=sunAngle*blocker.t*pixelsPerUnit;
    float reach=smoothstep(.25f,1.35f,spread/float(radius));
    float correction=clamp(total*.18f,-.27f,.27f);
    if (sunFraction>=0) correction=clamp(correction,-sunFraction,brightFraction);
    return correction*reach*sunSoftening*sunStrength;
}
