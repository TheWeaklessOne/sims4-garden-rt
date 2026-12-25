#pragma once
#include "dxbc_container.h"

// Keep the game's reflection map, sun and fog. Reduce the distortion of
// the projected UV, then increase reflection only in the Fresnel midrange.
struct TS4Water {
 static bool build(unsigned hash,const void *bytes,size_t size,std::vector<unsigned char>& output) {
  if(hash!=0xb34948f3 || size!=3608)return false;
  unsigned check=2166136261u;
  auto b=static_cast<const unsigned char*>(bytes);
  for(size_t i=0;i<size;++i)check=(check^b[i])*16777619u;
  if(check!=hash)return false;
  using namespace ts4skin::detail;
  using Words=std::vector<u32>;
  Container file;
  if(!parse(bytes,size,file))return false;
  auto* code=find(file,fourcc("SHEX"));
  if(!code || code->data.size()!=799*4)return false;
  Words t(799);
  memcpy(t.data(),code->data.data(),799*4);
  const Words distort={0x08000038,0x001000a2,0,0x00100d56,0,0x00208556,0,9};
  const Words weight ={0x08000038,0x00100082,1,0x0010003a,1,0x0020802a,0,9};
  if(Words(t.begin()+595,t.begin()+603)!=distort || Words(t.begin()+719,t.begin()+727)!=weight)return false;
  // r2.w is dead here. w' = saturate(w + 0.44*w*(1-w)).
  t.insert(t.begin()+727,{
   0x09000032,0x00100082,2,0x0010003a,1,0x00004001,0xbee147ae,0x00004001,0x3ee147ae,
   0x09002032,0x00100082,1,0x0010003a,1,0x0010003a,2,0x0010003a,1});
  t.insert(t.begin()+603,{0x07000038,0x001000a2,0,0x00100d56,0,0x00004001,0x3f547ae1});
  t[1]=static_cast<unsigned>(t.size());
  code->data.resize(t.size()*4);
  memcpy(code->data.data(),t.data(),t.size()*4);
  output=ts4skin::detail::build(file);
  return !output.empty();
 }
};
