#pragma once
// Included after the CPU definitions in gather/scene.h.
namespace gather::detail {
namespace pose_detail {
struct Vertex {
 float xyz[3];
 float d[2]; // signed distance to the two SimSkin discard thresholds
};
// Interpolate in world space before projection. Both TEXCOORD1 components
// use perspective-correct interpolation in the corresponding game PS.
inline unsigned clipPlane(const Vertex* in,unsigned count,unsigned plane,Vertex* out){
 unsigned written=0;
 for(unsigned i=0;i<count;++i){
  const auto& a=in[i];
  const auto& b=in[(i+1)%count];
  const float da=a.d[plane],db=b.d[plane];
  if(da>=0)out[written++]=a;
  if((da<0&&db>0)||(da>0&&db<0)){
   auto& edge=out[written++];
   // Use a symmetric expression so two faces sharing an edge agree even
   // when they visit their two endpoints in the opposite order.
   const double denominator=double(db)-da;
   auto mix=[&](float x,float y){return float((double(db)*x-double(da)*y)/denominator);};
   for(unsigned k=0;k<3;++k)edge.xyz[k]=mix(a.xyz[k],b.xyz[k]);
   edge.d[plane]=0;
   edge.d[1-plane]=mix(a.d[1-plane],b.d[1-plane]);
  }
 }
 return written;
}
} // namespace pose_detail

inline bool appendPoseCut(Snapshot& s,const Inverse& inv,const float* src,unsigned n,unsigned stride,unsigned cut){
 auto& dest=s.dynamics;
 const auto start=dest.size();
 auto reject=[&](){dest.resize(start);++s.stats.poseCutMiss;return false;};
 if(!src||!n||n%3||n>196608||!cut||cut>3||stride!=((cut&2)?9u:8u)||start%9)return reject();
 s.stats.poseCutInput+=n/3;
 for(unsigned i=0;i<n;i+=3,src+=3*stride){
  pose_detail::Vertex face[5]{},temp[4]{};
  unsigned outside=0,all=cut;
  for(unsigned j=0;j<3;++j){
   auto* v=src+j*stride;
   auto& p=face[j];
   if(!inv.vertex(v,true,p.xyz,s.stats))return reject();
   p.d[0]=(cut&1)?v[7]-.001f:0.f;
   p.d[1]=(cut&2)?v[8]:0.f;
   if(!std::isfinite(p.d[0])||!std::isfinite(p.d[1]))return reject();
   const unsigned flags=unsigned(p.d[0]<0)|(unsigned(p.d[1]<0)<<1);
   outside|=flags;
   all&=flags;
  }
  if(all)continue;
  const auto* poly=face;
  unsigned count=3;
  if(outside&1){
   count=pose_detail::clipPlane(face,3,0,temp);
   poly=temp;
  }
  if(count<3)continue;
  if(outside&2){
   auto* target=poly==face?temp:face;
   count=pose_detail::clipPlane(poly,count,1,target);
   poly=target;
  }
  if(count<3)continue;
  auto first=dest.size();
  dest.resize(first+size_t(count-2)*9);
  for(unsigned j=2;j<count;++j){
   for(unsigned k:{0u,j-1,j}){
    std::memcpy(dest.data()+first,poly[k].xyz,3*sizeof(float));
    first+=3;
   }
  }
 }
 s.stats.poseCutKept+=unsigned((dest.size()-start)/9);
 s.stats.vertices+=n;
 ++s.stats.captured;
 return true;
}
} // namespace gather::detail
