#ifndef TS4_MOTION_DETAIL_AXIS_INCLUDED
#define TS4_MOTION_DETAIL_AXIS_INCLUDED
// Read lobeMap, the resolved rays. The trace map keeps the re-entry flag in
// the sign of alpha, and a wide lobe has lost the detail stored over there.
// The current-frame pass does not know which direction the previous camera
// moved in. Only cap motion if no image axis carries substantial reflection
// detail relative to that axis' receiver. This protects crossing textures.
float4 detailWitness(uint2 p,float w,float virtualW,uint kind,float3 incident,float4 premul) {
    float4 hit=motionWitness(w,virtualW,kind,incident,premul);
    [branch] if (hit.z>0.f && all(p>=stepSize) && all(p+stepSize<uint2(width,height))) {
        const int2 center=int2(p/stepSize);
        const float3 luma=float3(.2126f,.7152f,.0722f);
        const float4 central=lobeMap[center];
        const float surface=dot(incoming(original[p].rgb),luma);
        const float ray=dot(central.rgb,luma)/max(.01f,central.a);
        float2 floorLow=surface.xx,floorHigh=surface.xx;
        float2 rayLow=ray.xx,rayHigh=ray.xx;
        bool valid=central.a>.01f;
        static const int2 axis[4]={int2(-1,0),int2(1,0),int2(0,-1),int2(0,1)};
        [unroll] for(int i=0;i<4;i++) {
            int2 cell=center+axis[i];
            int2 tap=int2(p)+axis[i]*int(stepSize);
            float4 k=planeMap[cell],s=lobeMap[cell];
            valid=valid && k.w>0 && abs(k.w-w)<=max(.008f,.035f*w) && k.z>0 &&
                abs(k.z-virtualW)<=max(.02f,.035f*virtualW) && s.a>.01f &&
                metaKind(effectMap[cell].a)==(kind&15u);
            float a=dot(incoming(original[tap].rgb),luma),b=dot(s.rgb,luma)/max(.01f,s.a);
            floorLow[i/2]=min(floorLow[i/2],a);
            floorHigh[i/2]=max(floorHigh[i/2],a);
            rayLow[i/2]=min(rayLow[i/2],b);
            rayHigh[i/2]=max(rayHigh[i/2],b);
        }
        if(valid) {
            float direct=dot(incident,luma)*(1.f-premul.a);
            float2 carrier=(floorHigh-floorLow)*clamp(direct/max(.0001f,surface),0.f,3.f);
            float2 reflected=(rayHigh-rayLow)*premul.a;
            float2 power=reflected*reflected;
            float2 fraction=power/max(1.e-10f,power+carrier*carrier);
            float level=direct+dot(premul.rgb,luma);
            float display=max(carrier.x,carrier.y)/(2.f*sqrt(max(level,1.e-5f)));
            float visible=smoothstep(.5f/255.f,2.f/255.f,display);
            hit.z=min(hit.z,lerp(1.f,max(fraction.x,fraction.y),visible));
        }
    }
    return hit.z>.015f ? hit : 0.f;
}
void emitDetailMotion(uint2 p,float w,float v,uint kind,float3 incident,float4 premul) {
    if ((hasMaterial & 64u)!=0u) reflectionMotion[p]=detailWitness(p,w,v,kind,incident,premul);
}
#endif
