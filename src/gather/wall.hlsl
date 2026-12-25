// Vertex shader for the four verified TS4 Walls variants. This pipeline is
// used solely with D3D11_SO_NO_RASTERIZED_STREAM. Preserve all input registers.
cbuffer WallObject : register(b0) { float4 objectRows[10]; };
cbuffer WallScale : register(b1) { float4 scale; };
struct IA {
 float4 p : POSITION;
 float4 t0 : TEXCOORD0;
 float4 t1 : TEXCOORD1;
 float4 t3 : TEXCOORD3;
 float t2 : TEXCOORD2;
 uint4 state : TEXCOORD4;
 float4 t5 : TEXCOORD5;
};
struct Output {
 float4 a : SV_Position;
 float4 b : TEXCOORD0;
 float4 flags : TEXCOORD1;
};
float3 world(float4 p) {
 return float3(dot(objectRows[0],p),dot(objectRows[1],p),dot(objectRows[2],p));
}
Output main(IA input){
 float4 p=(input.p*scale.x)*(1.0/256.0);
 float3 c=objectRows[9].xyz;
 float t=min(min(max(float(input.state.x),c.x),c.y),
             1.0-min(float(input.state.w>=8u),c.z));
 Output o;
 o.a=float4(world(float4(p.x,p.w,p.z,1.0)),t);
 o.b=float4(world(float4(p.xyz,1.0)),float(input.state.x));
 o.flags=float4(float(input.state.w),c);
 return o;
}
