// Optional SO-only pass for large AnimatedTree 0fd5ef02/099e9768 batches.
// TEXCOORD6 is a pre-clip eye - world vector. Test all three triangle
// vertices together. Keep offscreen casters, including those behind the eye.
struct V {
 float4 c0:COLOR0;
 float4 c1:COLOR1;
 float4 uv0:TEXCOORD0;
 float4 uv1:TEXCOORD1;
 float4 uv2:TEXCOORD2;
 float3 uv3:TEXCOORD3;
 float3 uv5:TEXCOORD5;
 float3 dir:TEXCOORD6;
 float4 uv7:TEXCOORD7;
 float4 pos:SV_Position;
};
struct Output {
 float4 pos:SV_Position;
};
[maxvertexcount(3)]
void main(triangle V tri[3],inout TriangleStream<Output> stream) {
 // Screen scene radius <=64, origin quantized in 8-unit tiles. Include
 // 4 units for quantization plus an extra 0.5 for numerical guard.
 float3 lo=min(tri[0].dir,min(tri[1].dir,tri[2].dir));
 float3 hi=max(tri[0].dir,max(tri[1].dir,tri[2].dir));
 if(any(lo>68.5)||any(hi< -68.5))return;
 [unroll] for(int i=0;i<3;i++) {
  Output o;
  o.pos=tri[i].pos;
  stream.Append(o);
 }
 stream.RestartStrip();
}
