// Receiver-space filtering for composeScreen. Confidence is premultiplied,
// material response is applied at the full-resolution destination afterward.
// Integer metadata is exact in FP16. Negative ray alpha and W<=0 never mix in.
{
    // Position of the pixel on the grid of trace samples. Both kernels end at
    // zero inside the 4x4 window, so no pixel sees more cells on one side.
    float neutral=debug==13?.5f:debug==3?1.f:0.f;
    float3 sum=0;
    float4 specSum=0;
    float specWeights=0,weights=0,stocks=0;
    float motionSupport=0,motionTotal=0;
    const bool resolveSpec=response>0 && (!pane || reflection.w>0);
    const float2 place=(float2(spot)-float2(cellSpot()))/float(stepSize);
    const int2 base=int2(floor(place))-1;
    const float2 t=place-floor(place);
    const bool same=windowMixed==0u && native.sun>=0.f && abs(metaGloss(middle.code)-gloss)<=.09f &&
        abs(middle.offset-dot(ng,rel))<.4f*scale;
    [branch] if (same) {
        // The sum below for one plane and one material, term by term. A pixel lies
        // on a sample or halfway between two, so there are two rows of weights.
        const bool2 between=t>0.f;
        const float4 wideX=between.x?float4(.5f,1.f,1.f,.5f):float4(1.f,1.f,1.f,0.f);
        const float4 wideY=between.y?float4(.5f,1.f,1.f,.5f):float4(1.f,1.f,1.f,0.f);
        const float4 bellX=between.x?float4(0.f,.5f,.5f,0.f):float4(.125f,.75f,.125f,0.f);
        const float4 bellY=between.y?float4(0.f,.5f,.5f,0.f):float4(.125f,.75f,.125f,0.f);
        const bool mirrored=resolveSpec && middle.spec.w>=-.75f;
        [unroll] for (int j=0;j<16;++j) {
            const int2 at=int2(j&3,j>>2);
            const ComposeCell tap=windowCell(base+at);
            const float used=(at.x==3 && !between.x) || (at.y==3 && !between.y)?0.f:1.f;
            const float wide=used*(wideX[at.x]*wideY[at.y]+1.e-4f),narrow=used*(bellX[at.x]*bellY[at.y]+1.e-4f);
            sum+=wide*(tap.change-neutral);
            weights+=wide;
            stocks+=narrow;
            occlusion+=float2(wide,narrow)*metaOcclusion(tap.code);
            specSum+=narrow*tap.spec;
            if (windowStock!=0u) stock+=narrow*float2(tap.stock.x,1.f)*tap.stock.y;
        }
        specWeights=mirrored?stocks:0.f;
        if (!mirrored) specSum=0.f;
        // All cells agree about the distance of the image, see sameSurface.
        if (virtualW>0) motionTotal=motionSupport=specSum.w;
    } else {
        // On a sample the last row and column have no weight.
        const int2 taps=select(t>0.f,int2(4,4),int2(3,3));
        const int count=taps.x*taps.y;
        int2 at=int2(-1,0);
        [loop] for (int i=0;i<count;++i) {
            ++at.x;
            if (at.x==taps.x) at=int2(0,at.y+1);
            if (moved && (any(base+at<windowFirst) || any(base+at>=windowFirst+windowSide))) continue;
            const ComposeCell tap=windowCell(base+at);
            if (tap.w<=0.f) continue;
            const float2 d=abs(float2(at)-1.f-t);
            const float2 box=min(1.f,2.f-d);
            const float2 rest=max(0.f,1.5f-d),bell=select(d<.5f,.75f-d*d,.5f*rest*rest);
            // A moved center can lie at the very end of the window.
            const float wide=box.x*box.y+1.e-4f,narrow=bell.x*bell.y+1.e-4f;
            float plane=1.f,affinity=1.f,light=1.f;
            float4 spec=max(0.f,tap.spec);
            bool mirrored=resolveSpec && tap.spec.w>=-.75f;
            const float agreement=dot(ng,tap.normal);
            if (agreement<.93f || metaKind(tap.code)!=kind) continue;
            plane=saturate(1.f-abs(tap.offset-dot(tap.normal,spotRel))/(scale*1.35f));
            light=lightAffinity(tap.code,pcf,native.sun>=0);
            mirrored=mirrored && agreement>=(pane?.9995f:.987f);
            const float dg=abs(metaGloss(tap.code)-gloss);
            const float da=(all(base+at==cell) || tap.code<0) ? 0.f : abs(metaRoot(tap.code)-amplitude);
            affinity=(1.f-smoothstep(.09f,.30f,dg))*(1.f-smoothstep(.10f,.34f,da));
            spec=boundCoarse(spec,tap.marker,response);
            sum+=wide*plane*light*(tap.change-neutral);
            weights+=wide*plane;
            stock+=narrow*plane*float2(tap.stock.x,1.f)*tap.stock.y;
            stocks+=narrow*plane;
            if (native.sun>=0.f) {
                const float2 hidden=metaOcclusion(tap.code);
                occlusion.x+=wide*plane*light*hidden.x;
                occlusion.y+=narrow*plane*light*hidden.y;
            }
            if (!mirrored) continue;
            const float wt=narrow*plane*affinity;
            specSum+=wt*spec;
            specWeights+=wt;
            if (virtualW>0) {
                const float contribution=wt*spec.w;
                motionTotal+=contribution;
                if (tap.marker>0 && abs(tap.marker-virtualW)<max(.08f,virtualW*.035f)) motionSupport+=contribution;
            }
        }
    }
    if (!pane) {
        const float norm=1.f/max(weights,1.e-5f);
        change=neutral+sum*norm;
        occlusion*=float2(norm,1.f/max(stocks,1.e-5f));
        stock=stock.y>0.f?float2(stock.x/stock.y,stock.y/max(stocks,1.e-5f)):0.f;
    }
    eligible=resolveSpec && specWeights>1.e-7f;
    reflection=eligible ? specSum/max(specWeights,1.e-7f) : 0;
    if (motionTotal<=0 || motionSupport<motionTotal*.8f) virtualW=0;
}
