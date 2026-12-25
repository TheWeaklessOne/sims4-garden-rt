// Stream output of buildings and street furniture. V is generated from the
// output signature of the game's vertex shader, one copy per layout.
struct Output { float4 pos:SV_Position; };
[maxvertexcount(3)]
void main(triangle V tri[3],inout TriangleStream<Output> stream) {
 // Same box as tree.hlsl, the 64-unit scene plus tile quantization. Keep
 // everything around the camera, a facade behind the eye still reflects.
#if defined(EYE)
 float3 lo=min(tri[0].EYE.xyz,min(tri[1].EYE.xyz,tri[2].EYE.xyz));
 float3 hi=max(tri[0].EYE.xyz,max(tri[1].EYE.xyz,tri[2].EYE.xyz));
 if(any(lo>68.5)||any(hi< -68.5))return;
#else
 // No eye vector in the short layouts. View depth never exceeds distance.
 float3 w=float3(tri[0].P0.w,tri[1].P0.w,tri[2].P0.w);
 if(all(w>68.5)||all(w< -68.5))return;
#endif
 [unroll] for(int i=0;i<3;i++) {
  Output o;
  o.pos=tri[i].P0;
  stream.Append(o);
 }
 stream.RestartStrip();
}
