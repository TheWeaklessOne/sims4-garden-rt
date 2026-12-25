#ifndef GARDEN_HYDRO
#define GARDEN_HYDRO

// A visible FlatMirror can intercept a first specular ray to the wall
// behind it. The wall is only a candidate, never the mirror surface itself.
// Validate the raster footprint again at the actual crossing, including Z,
// to avoid reflecting from the entire wall or through an opaque foreground.
bool hydroMirrorAt(float3 pos,out float3 anchor,out float3 n) {
    anchor=n=0;
    float3 v=pos-eye;
    float w=dot(v,projectionW);
    if (w<=.01f) return false;
    float2 ndc=float2(dot(v,projectionX),dot(v,projectionY))/w;
    float2 q=(ndc*float2(.5f,-.5f)+.5f)*float2(width,height)+jitter;
    if (any(q<0.f)||any(q>=float2(width,height))) return false;
    uint2 pixel=uint2(q);
    float4 m=hydroTex[pixel];
    if (m.x>=0.f || dot(m.yzw,m.yzw)<.99f) return false;
    float z=cameraW(depthTex[pixel]);
    if (!hydroVisible(m.x,z)) return false;
    anchor=eye+rayVector(pixel)*z;
    n=normalize(m.yzw);
    return true;
}
// coarse is the part of confidence borrowed from a spatial pre-clip average.
// The caller needs it to keep the same bound as for a direct ray.
bool hydroBounce(float3 pos,float3 r,Hit h,out float3 color,out float confidence,out float coarse) {
    color=0;
    confidence=0.f;
    coarse=0.f;
    if ((hasMaterial&136u)!=136u || h.t<=bias || h.id>=staticCount) return false;
    uint kind=faces[h.id].kind;
    if (kind!=2u && kind!=4u) return false;
    float3 anchor=0,n=0;
    float3 endpoint=pos+r*h.t;
    if (!hydroMirrorAt(endpoint,anchor,n)) return false;
    float den=dot(n,r);
    if (den>=-.07f) return false;
    float t=dot(anchor-pos,n)/den;
    if (t<=2.f*bias || t>h.t || (h.t-t)*(-den)>.3f) return false;
    float3 crossing=pos+r*t,checkPos=0,checkN=0;
    if (!hydroMirrorAt(crossing,checkPos,checkN)) return false;
    if (dot(n,checkN)<.9995f || abs(dot(checkPos-crossing,n))>max(.002f,bias*2.f)) return false;

    // At this point the backing wall really is behind a mirror. A miss
    // leaves no radiance, rather than incorrectly exposing the wall.
    float remaining=reflectionDistance-t;
    if (remaining<=2.f*bias) return true;
    float3 next=reflect(r,n);
    float3 start=crossing+n*bias;
    Hit second=closest(start,next,bias,remaining);
    if (second.t<=0.f || second.id==h.id || faces[second.id].kind==9u) return true;
    float support=0.f,donor=0.f;
    float3 candidate=0;
    if (resolveRadiance(second,start+next*second.t,candidate,support,.46f,donor)) {
        color=candidate;
        float loss=.78f*saturate(1.f-second.t/remaining);
        confidence=support*loss;
        coarse=donor*loss;
    }
    return true;
}

// Water is an independent primary surface. Only reflective water sends a
// ray. Both the unprojected water pass and the mirror keep native color.
// A negative plane depth isolates this payload from opaque blur kernels.
bool traceHydro(uint2 cell,uint2 pixel,float opaqueW) {
    if ((hasMaterial&8u)==0) return false;
    float4 data=hydroTex[pixel];
    if (!hydroVisible(data.x,opaqueW)) return false;
    if (data.x<0.f || data.x>128.f || all(data.yzw==0.f) ||
        ((effects&2u)==0 && debug!=4u && debug!=6u && debug!=8u)) return true;
    float3 n,stock;
    float weight;
    hydroDecode(data,n,stock,weight);
    if (weight<=0.f) return true;
    float3 v=rayVector(pixel);
    float3 view=normalize(v);
    float3 r=reflect(view,n);
    if (view.y>=0.f || r.y<=.01f || dot(n,view)>=-.01f) return true;
    float3 pos=eye+v*data.x+n*bias;
    Hit h=closest(pos,r,bias,reflectionDistance);
    if (h.t<=0.f || faces[h.id].kind==9u) return true;
    float3 energy;
    float confidence;
    uint source=radiance(h,pos+r*h.t,energy,confidence);
    if (source==0u || confidence<=0.f) return true;
    float blend=confidence*(1.f-smoothstep(.55f,1.f,h.t/reflectionDistance));
    if (blend<=0.f) return true;
    planeMap[cell]=float4(n,-data.x);
    // The t2 sample enters a display-domain lerp in 0xb34948f3. Store the
    // incident color in that same domain. Weight and t2 itself stay full-res.
    specMap[cell]=float4(sqrt(saturate(energy))*blend,blend);
    effectMap[cell]=float4(float(source),weight,0.f,1.f);
    return true;
}

bool composeHydro(uint2 pixel,float opaqueW,float4 src,float4 fallback) {
    if ((hasMaterial&8u)==0) return false;
    float4 data=hydroTex[pixel];
    if (!hydroVisible(data.x,opaqueW)) return false;
    outputTex[pixel]=fallback;
    bool mirror=data.x<0.f;
    bool bank=all(data.yzw==0.f);
    if (debug==1u) {
        float3 mask=mirror?float3(.95f,.25f,.76f):bank?float3(.15f,.35f,.86f):float3(.1f,.88f,.95f);
        outputTex[pixel]=float4(mask,src.a);
        return true;
    }
    if (mirror || bank) return true;
    float3 n,stock;
    float weight;
    hydroDecode(data,n,stock,weight);
    if (debug==2u || debug==9u) {
        outputTex[pixel]=float4(debug==2u?n*.5f+.5f:weight.xxx,src.a);
        return true;
    }
    uint2 cell=pixel/stepSize;
    float4 middle=planeMap[cell];
    if (middle.w>=0.f || weight<=0.f) return true;
    float y=rayVector(pixel).y*data.x;
    float tol=max(.008f,.0015f*data.x);
    // Never grow the reflected image over a missed ray, shore, foreground,
    // or unrelated body of water. Suppress specular bleeding between waves.
    if (abs(rayVector(samplePixel(cell)).y*(-middle.w)-y)>tol ||
        dot(n,middle.xyz)<.96f) return true;
    float4 sum=specMap[cell];
    if (debug==8u) {
        float4 evidence=effectMap[cell];
        float response=min(.55f,2.f*reflectStrength)*evidence.g*sum.a;
        float3 rgb=sum.rgb/max(1.e-6f,sum.a);
        outputTex[pixel]=float4(rgb*rgb,1.f)*response;
        return true;
    }
    float norm=1.f;
    if (stepSize>1u) {
        int2 d=int2(pixel)-int2(samplePixel(cell));
        [unroll] for (int i=1;i<4;i++) {
            int2 shift=int2((i&1)?d.x:0,(i&2)?d.y:0);
            if (((i&1) && d.x==0) || ((i&2) && d.y==0)) continue;
            int2 neighbor=int2(cell)+shift;
            if (any(neighbor<0) || any(uint2(neighbor)*stepSize>=uint2(width,height))) continue;
            float4 k=planeMap[neighbor];
            if (k.w>=0.f || abs(rayVector(samplePixel(neighbor)).y*(-k.w)-y)>tol) continue;
            float same=smoothstep(.96f,.999f,dot(n,k.xyz));
            sum+=same*specMap[neighbor];
            norm+=same;
        }
    }
    float4 sampleRGB=sum/norm;
    float factor=min(.55f,2.f*reflectStrength)*weight;
    // The native blend, Fresnel and fog were applied by the game. Remove
    // just the fraction of stock t2 being replaced. A miss has exact fallback.
    float3 delta=factor*(sampleRGB.rgb-sampleRGB.a*stock);
    if (debug==0u) outputTex[pixel]=float4(saturate(src.rgb+delta),src.a);
    else if (debug==4u) outputTex[pixel]=float4(sampleRGB.rgb/max(1.e-6f,sampleRGB.a),src.a);
    else if (debug==6u) {
        float source=effectMap[cell].r;
        float3 shown=source==1.f?float3(0,1,0):source==2.f?float3(1,.35f,0):float3(.2f,.65f,1);
        outputTex[pixel]=float4(shown,src.a);
    }
    else if (debug==7u) {
        float3 lit=saturate(src.rgb+delta);
        outputTex[pixel]=float4(saturate(.5f+3.f*(lit*lit-src.rgb*src.rgb)),src.a);
    }
    return true;
}
#endif
