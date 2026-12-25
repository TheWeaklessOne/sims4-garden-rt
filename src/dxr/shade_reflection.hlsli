// The frame is display-referred, so neon and a white wall both end at one. A
// reflection scales that value down and the sign turns gray. Give programs that
// add their own light a part of the lost range back. One factor for all three
// channels keeps the hue. It follows the triangle, so a remembered color gets
// the same gain as a visible one and nothing changes at the picture border.
float3 selfLit(float3 color,uint id) {
    [branch] if (glow<=0.f || id>=staticCount) return color;
    uint tag=tags[id];
    if (tag!=0x204u && tag!=0x104u) return color;
    float top=max(color.r,max(color.g,color.b));
    return color*(1.f+glow*smoothstep(.12f,.7f,top));
}

static const float missRange=1.e4f; // the last code of packRange

struct SpecularRay {
    float3 color;
    float support;
    float virtualW;
    uint source;
    bool freshReceiver;
    bool unknown;   // a confirmed surface without any color, unlike a miss
    float range;    // distance to the first hit
};

float3 sourceColor(uint source) {
    return source==1u?float3(0,1,0):source==2u?float3(1,.35f,0):
           source==3u?float3(.2f,.65f,1):source==4u?float3(1,0,1):0;
}

SpecularRay traceGloss(uint primary,uint kind,float3 pos,float3 d,float3 ng,float3 ns,
                       float primaryW,float primaryDistance,float widthOfImage,float response,bool uncovered) {
    SpecularRay ray=(SpecularRay)0;
    // A miss lies behind every object. A shorter distance here would cut off
    // the glow of a lamp along the upper edge of the wall behind it.
    ray.range=missRange;
    float3 r=reflect(d,ns);
    Hit h=closest(pos,r,bias,reflectionDistance);
    // The side of a slab lying on the ground is a few centimeters high. Its
    // image in the wet ground at its foot is a black line around the slab.
    // The ground also runs on under a pavement that lies a centimeter above it.
    // There the ray meets the pavement from below. Look over both, everything
    // higher is found again.
    [branch] if (h.t>=0.f && h.t<1.f && ng.y>.9f && (kind==1u || kind==5u || kind==7u)) {
        const Face side=faces[h.id];
        const bool edge=h.t<.25f && abs(side.normal.y)<.5f;
        const bool under=abs(side.normal.y)>.98f && dot(ng,r)*h.t<lowStep;
        [branch] if ((edge || under) && (side.kind==1u || side.kind==5u || side.kind==7u)) {
            const float3 over=pos+ng*lowStep;
            const Hit beyond=closest(over,r,bias,reflectionDistance);
            if (beyond.t<0.f || beyond.t>h.t+lowStep) {h=beyond;pos=over;}
        }
    }
    if (h.t<0 || h.id==primary) return ray;
    ray.range=h.t;
    float3 hitPosition=pos+r*h.t;
    float quality,coarse=0;
    // A mirror crossing prevents an unrelated backing wall becoming visible.
    if (hydroBounce(pos,r,h,ray.color,quality,coarse)) ray.source=quality>0.f?4u:0u;
    else ray.source=resolveRadiance(h,hitPosition,ray.color,quality,.46f,coarse);
    ray.unknown=ray.source==0u;
    if (ray.source==1u) {
        // The previous pixel did not receive any reflections. A real, new
        // observation cannot inherit the fade from a different receiver.
        float inside=insideBorder(hitPosition);
        float loss=history && h.id<staticCount ?
            returnLoss(faces[h.id].center.stamp,faces[h.id].center.rgb.x) : 0.f;
        if (uncovered && loss>0.f) {
            quality=min(1.f,quality+loss*inside);
            ray.freshReceiver=true;
        }
        // The cone reads the raster. Leave it together with the raster color.
        ray.color=lerp(ray.color,glossyFootprint(hitPosition,h,widthOfImage,ray.color),inside);
        // Reflection of a fixed world point across a stationary planar surface.
        // Never feed an unrelated geometry vector to a moving actor, transparent
        // overlay, water, waving plant, recalled sample, or normal-map glint.
        if ((hasMaterial&64u)!=0 && kind!=glassKind &&
            primary<staticCount && h.id<staticCount && faces[h.id].kind!=6u &&
            faces[h.id].kind!=8u && tags[min(h.id,staticCount-1u)]!=0x104u &&
            dot(ng,ns)>=.998f && motionClass(kind,ng)!=0u)
            ray.virtualW=primaryW*(1.f+h.t/max(.001f,primaryDistance));
    }
    if (ray.source!=0u && ray.source!=4u) ray.color=selfLit(ray.color,h.id);
    // A reflection is radiance, not a local point light. Only fade as the
    // endpoint approaches the traversal limit. Finite roughness changes the
    // footprint, not the sampled energy of a constant field.
    float reach=1.f-smoothstep(.55f,1.f,h.t/reflectionDistance);
    ray.support=quality*reach;
    if (coarse>0) ray.virtualW=-coarse*reach;
    return ray;
}

float4 traceWeight(SpecularRay ray,float response) {
    float4 signal=boundCoarse(float4(ray.color,1.f)*ray.support,ray.virtualW,response);
    return applyReceiver(signal,response);
}

bool wantSpecular() {
    return (effects&2u)!=0 || debug==4 || debug==6 || debug==8;
}

float4 packSpec(SpecularRay ray,float response) {
    float4 value=debug==8u?traceWeight(ray,response):float4(ray.color,1.f)*ray.support;
    if(ray.freshReceiver)value.a=-value.a;
    if(ray.unknown)value=float4(0,0,0,-3);
    return value;
}

// RGB and absolute confidence always describe this frame. Only the sign
// is carried across dispatches. -2 means no receiver, [-1,0) means continue
// trusting a newly exposed, directly observed endpoint during re-entry.
// -3 is a receiver whose ray stopped at a surface of unknown color.
float4 readSpec(int2 cell) {
    float4 value=specMap[cell];
    value.a=value.a< -2.5f ? 0.f : value.a< -1.5f ? -1.f : abs(value.a);
    return value;
}

// Transparent surfaces are depth-validated from their own raster pass. Keep
// transmission in the stock image; there is no opaque glass shadow primitive.
bool frontPane(uint2 pixel,float w,float3 d,out float3 n,out float paneW,out float amount) {
    n=0; paneW=amount=0;
    if ((hasMaterial&16u)==0) return false;
    if (!glassSurface(pixel,d,w,n,paneW,amount) || paneW>128.f) return false;
    float hydroW=hydroDepth(pixel,w);
    return hydroW<=0.f || paneW<=hydroW;
}
