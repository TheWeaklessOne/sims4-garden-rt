// Input/output order is deliberately shader-specific. For example, on
// wall 3 COLOR0 is packed in TEXCOORD4.z and TEXCOORD0 is a full float4.
cbuffer Placement : register(b13) { uint basePixel; };
struct V {
#if LINK==0 || LINK==6
    float3 t0 : TEXCOORD0;
    float4 t1 : TEXCOORD1;
    float4 t2 : TEXCOORD2;
    float3 t4 : TEXCOORD4;
    float3 t5 : TEXCOORD5;
#if LINK==6
    float4 c0 : COLOR0;
#endif
#elif LINK==3
    float4 t0 : TEXCOORD0;
    float4 t1 : TEXCOORD1;
    float4 t2 : TEXCOORD2;
    float4 t3 : TEXCOORD3;
    float2 t4 : TEXCOORD4;
    float c0 : COLOR0;
    float4 t7 : TEXCOORD7;
    float4 c1 : COLOR1;
#elif LINK==5
    float2 t0 : TEXCOORD0;
    float2 t4 : TEXCOORD4;
    float3 t1 : TEXCOORD1;
    float c0 : COLOR0;
    float4 t2 : TEXCOORD2;
    float4 t3 : TEXCOORD3;
#else
    float2 t0 : TEXCOORD0;
    float2 t4 : TEXCOORD4;
    float4 t1 : TEXCOORD1;
    float4 t2 : TEXCOORD2;
    float4 t3 : TEXCOORD3;
#if LINK==4
    float4 t5 : TEXCOORD5;
#endif
    float4 t7 : TEXCOORD7;
    float c0 : COLOR0;
#if LINK==2 || LINK==4
    float4 c1 : COLOR1;
#endif
#endif
    float4 p : SV_Position;
};

// Symmetric quadrature on the triangle in affine space, without a division
// by clip W. Vertex i has weight 2/3. Both others have weight 1/6.
#define MEASURE(field) o.field=(v[0].field+v[1].field+v[2].field)*(1.0/6.0)+v[i].field*0.5
[maxvertexcount(3)]
void main(triangle V v[3], uint id : SV_PrimitiveID, inout PointStream<V> probes) {
    if (basePixel>65533 || id>=21845) return;
    uint start=basePixel+3*id;
    if (start>65533) return;
    [unroll] for (uint i=0;i<3;i++) {
        V o;
        MEASURE(t0); MEASURE(t1); MEASURE(t2); MEASURE(t4);
#if LINK==6
        MEASURE(c0);
#elif LINK!=0
        MEASURE(t3); MEASURE(c0);
#endif
#if LINK==0 || LINK==4 || LINK==6
        MEASURE(t5);
#endif
#if LINK!=0 && LINK!=5 && LINK!=6
        MEASURE(t7);
#endif
#if LINK==2 || LINK==3 || LINK==4
        MEASURE(c1);
#endif
        uint pixel=start+i;
        float2 center=float2(pixel&255u,pixel>>8)+0.5;
        o.p=float4(center*float2(2.0/256.0,-2.0/256.0)+float2(-1,1),0.5,1.0);
        probes.Append(o);
    }
}
