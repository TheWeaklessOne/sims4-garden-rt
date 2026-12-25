#pragma once
// The ray traced light of a frame: what it needs from the captures and when it may run.
#include "dxr/screen_rt.h"
#include "dxr/material_capture.h"
#include "glass/capture.h"
#include "hydro/capture.h"
#include "lamps/reader.h"
#include "scene/screen_scene.h"
#include "scene/async_screen_scene.h"
#include "probe/sun_hold.h"
#include "log.h"

namespace gardenrt {
using SurfaceRenderer=ts4dxr::ScreenBackend;
// Strengths from garden-rt.ini, the rest is fixed below.
struct SurfaceSettings{
 unsigned effects{},debug{}; // effects: 1 occlusion, 2 reflections, 4 indirect light
 float ao=.5f,reflection=.58f,indirect=.72f,solar=.68f;
 float lampStrength=.75f,emission=1.f,fire=1.f,windows=1.f;
 bool operator==(const SurfaceSettings&) const = default;
};
struct SurfaceWorld{
 // Rays start at every second pixel and four frames share the pattern.
 static constexpr unsigned step=2,samples=4,sunSamples=3;
 static constexpr float sunAngle=.035f,sunDistance=3.f,sunSoftening=.72f,sunBounce=2.8f;
 ts4dxr::MaterialCapture materials;
 ts4glass::Capture glass;
 ts4hydro::Capture hydro;
 ts4lamps::Reader lamps;
 uint64_t generation=0,snapshot=0,sceneVersion=0,attempt=0;
 unsigned lampCount=0,fireCount=0;
 // Seconds of burning. The flicker follows this clock, never the frames. It
 // runs down softly when the game is paused and goes on from the same place.
 double fireClock=0,firePace=0;long long fireTick=0;
 float flicker(bool still){
  LARGE_INTEGER now,rate;QueryPerformanceCounter(&now);QueryPerformanceFrequency(&rate);
  const double dt=fireTick?std::clamp(double(now.QuadPart-fireTick)/double(rate.QuadPart),0.,.1):0.;
  fireTick=now.QuadPart;
  firePace+=((still?0.:1.)-firePace)*(std::min)(1.,8.*dt);
  if(still&&firePace<.01)firePace=0;
  fireClock=std::fmod(fireClock+dt*firePace,1000.);
  return float(fireClock);
 }
 ts4dxr::GlowCounts glowCounts;
 bool invalidate=false;
 ts4scene::ScreenBuilder builder;
 ts4scene::AsyncScreenBuilder background;
 std::unique_ptr<SurfaceRenderer> api;
 const ts4scene::ScreenScene* data=nullptr;
 SurfaceSettings cfg{};
 unsigned w=0,h=0;
 uint64_t frame{},ok{},skips{},fail{},last{},retry{},busy{},restarts{};
 unsigned consecutive{};
 bool replace=false;
 bool immediateMesh=false;
 uint64_t urgent{},urgentFrames{},lastUrgent{},lastUrgentEpoch{};
 void defer(uint64_t f,const char* why){
  ++fail;replace=true;status=why;
  if(++consecutive>=3){retry=UINT64_MAX;status="dxr-suspended";}
  else retry=f+(consecutive==1?300:1800);
  // At once, the game may not live long enough for the status to settle.
  gardenlog::event("ray tracing failed: %s, %s, attempt %u of 3",why,api?api->error():"",consecutive);
 }
 const char* status="off";
 float eye[3]{},forward[3]{};
 float toLight[3]{0,1,0},sunPower{};
 SunHold sunHold{};
 // 1 under moonlight. Follows the measured light of the game slowly and
 // stays where it was while the probe has no sample.
 float night{};bool nightKnown{};
 void update(const gather::Result& s,uint64_t f,const ts4probe::Light& light){
  const bool current=ts4scene::AsyncScreenBuilder::currentSource(s,f);
  generation=current ? s->epoch+1 : 0;
  snapshot=generation?s->frame:0;
  sceneVersion=generation?s->version:0;
  sunPower=sunHold.sample(generation,f,cfg.effects!=0,cfg.solar,light,toLight);
  if(light.valid&&light.frame<=f&&f-light.frame<=24){
   const float energy=.2126f*light.color[0]+.7152f*light.color[1]+.0722f*light.color[2];
   if(energy>=0&&energy<1000){
    const float t=std::clamp((energy-.12f)/.4f,0.f,1.f),target=1-t*t*(3-2*t);
    night=nightKnown?night+std::clamp(target-night,-.02f,.02f):target;
    nightKnown=true;
   }
  }
  data=nullptr;
  if(!cfg.effects||!current){
   // A producer can restart at the old numeric IDs after a missing packet.
   // Neither the foreground cache nor a queued build may cross that gap.
   builder.reset();
   immediateMesh=false;
   background.update({},f);
   status=cfg.effects?"missing-geometry":"off";return;
  }
  static const gather::Snapshot noPose{};
  auto mov=gather::moving();
  auto pose=ts4scene::detail::moving(*s,mov.get());
  if(!pose||!ts4scene::AsyncScreenBuilder::currentPose(*s,*pose,f))pose=&noPose;
  const auto* g=&background.update(s,f,48.f,pose,true,&builder);
  // A fresh epoch, changed barrier or fast camera must never render old geometry.
  // Rebuild synchronously only when there is no safe packet for this Present.
  immediateMesh=!g->valid;
  if(immediateMesh||background.builtInline()){
   ++urgentFrames;
   if(lastUrgent!=s->frame||lastUrgentEpoch!=s->epoch){++urgent;lastUrgent=s->frame;lastUrgentEpoch=s->epoch;}
  }
  if(immediateMesh)g=&builder.update(*s,48.f,pose,true);
  if(!g->valid||g->xyz.empty()){status=g->error;return;}
  std::copy_n(s->camera.data(),3,eye);std::copy_n(s->camera.data()+32,3,forward);
  frame=f;data=g;
 }
 ID3D11ShaderResourceView* render(const ts4screen::Input& x,ID3D11ShaderResourceView* depth,const float* cam,float jx,float jy){
  if(!cfg.effects)return nullptr;
  ++skips;
  attempt=x.frame;lampCount=0;
  if(!data||x.frame>frame+2||x.frame<retry)return nullptr;
  float dot=0,dist2=0;
  for(unsigned k=0;k<3;++k){
   dot+=forward[k]*cam[32+k];
   float delta=eye[k]-cam[k];dist2+=delta*delta;
  }
  if(!(dot>=.7f&&dist2<=16.f)){status="camera-cut";return nullptr;}
  if(!api||replace||x.width!=w||x.height!=h){
   ComPtr<ID3D11Device> d;x.ctx->GetDevice(&d);
   if(replace)++restarts;
   replace=false;
   api=std::make_unique<SurfaceRenderer>();
   if(!api->init(d.Get(),x.width,x.height)){
    w=h=0;defer(x.frame,"init");return nullptr;
   }
   w=x.width;h=x.height;
  }
  // Foreground and worker serials can coincide. Tag the serial domain so
  // the DXR cache never reuses a different mesh merely because lengths match.
  const uint64_t domain=immediateMesh?(uint64_t(1)<<63):0;
  ts4dxr::ScreenFrame input{x.ctx,x.color,depth,cam,data->xyz.data(),data->tags.data(),UINT(data->xyz.size()/3),data->version|domain,x.frame};
  input.staticTriangles=data->staticTriangles;input.staticVersion=data->staticVersion|domain;
  // The builder rejects non-finite triangles and already knows which faces
  // agree with its predecessor.
  input.staticChecked=true;
  if(data->keepFrom&&data->keep.size()==data->staticTriangles){
   input.staticKeep=data->keep.data();input.staticKeepFrom=data->keepFrom|domain;input.staticKept=data->kept;
  }
  input.material=materials.texture(x.width,x.height);
  input.hasPCF=materials.packed();
  input.lighting=materials.lightingTexture(x.width,x.height);
  input.hydro=hydro.texture(x.width,x.height);
  input.hasMirror=input.hydro&&hydro.hasMirror();
  input.glass=glass.texture(x.width,x.height);
  bool still=false;
  input.lamps=lamps.read(cam,generation,cfg.lampStrength,cfg.fire>0,cfg.windows);
  if(input.lamps)lampCount=input.lamps->count;
  fireCount=cfg.fire>0?lamps.fires(&still):0;
  if(input.lamps||fireCount)input.lampList=lamps.all(input.lampListCount,fireCount>0);
  if(input.lamps||cfg.emission>0||fireCount)input.room=materials.roomTexture(x.width,x.height);
  input.reflectionMotion=(cfg.effects&2)&&!cfg.debug;
  input.epoch=generation;input.glow=&glowCounts;
  input.invalidate=invalidate||!last||last+1!=x.frame;
  ts4dxr::ScreenOptions o;
  o.effects=cfg.effects;o.debug=cfg.debug;o.samples=samples;o.step=step;
  o.aoStrength=cfg.ao;o.reflectionStrength=cfg.reflection;o.indirectStrength=cfg.indirect;
  o.jitterX=jx;o.jitterY=jy;
  o.sunStrength=sunPower;std::copy_n(toLight,3,o.sun);
  o.sunAngle=sunAngle;o.sunDistance=sunDistance;o.sunSamples=sunSamples;
  o.sunSoftening=sunSoftening;o.sunBounce=sunBounce;
  o.glow=1.2f*night;
  o.emission=cfg.emission;o.emissionLit=night;
  o.fire=fireCount?cfg.fire:0.f;o.fireClock=fireCount?flicker(still):0.f;
  x.ctx->ClearState();
  auto result=api->render(input,o);
  if(!result){
   if(api->broken())defer(x.frame,"render-broken");
   else if(std::strcmp(api->error(),"Screen DXR slots busy, keep original color")==0){status="busy";++busy;}
   else {status="render";++fail;}
   return nullptr;
  }
  consecutive=0;--skips;++ok;last=x.frame;status="ok";invalidate=false;
  return result;
 }
 void report(FILE* fp){
  materials.report(fp);
  glass.report(fp);hydro.report(fp);lamps.report(fp);
  fprintf(fp,"inputs active=%u retained=%u lamps=%u generation=%llu snapshot=%llu\n",
          api?api->inputs():0,api?api->retained():0,lampCount,generation,snapshot);
  background.report(fp);
  fprintf(fp,"handoff direct=%llu frames=%llu current=%d\n",urgent,urgentFrames,int(immediateMesh||background.builtInline()));
  const auto& g=glowCounts;
  fprintf(fp,"glow strength=%.2f fire=%.2f faces=%u lights=%u used=%u builds=%llu restarts=%llu pending=%d lastBuildUs=%u lastBuildFrames=%u frameUs=%u maxFrameUs=%u longFrames=%llu frames=%llu\n",
          cfg.emission,cfg.fire,g.faces,g.lights,g.used,g.builds,g.restarts,int(g.pending),g.buildUs,g.buildFrames,g.frameUs,g.maxFrameUs,g.longFrames,g.frames);
  glowCounts.maxFrameUs=0;
  fprintf(fp,"recovery busy=%llu restarts=%llu consecutive=%u retry=%llu\n",busy,restarts,consecutive,retry);
  fprintf(fp,"solar strength=%.3f night=%.2f pcf=%u\n",sunPower,night,UINT(materials.packed()));
  if(data)fprintf(fp,"cutaway restored=%u donors=%u\n",unsigned(data->restored),unsigned(data->donors));
  if(data)fprintf(fp,"objects static=%u moving=%zu staticVersion=%llu\n",data->staticTriangles,data->tags.size()-data->staticTriangles,data->staticVersion);
  if(data)fprintf(fp,"painted floor=%u wall=%u conflict=%u\n",data->paintedFloors,data->paintedWalls,data->colorConflicts);
  fprintf(fp,"surface status=%s effects=%u debug=%u size=%ux%u tri=%zu version=%llu frame=%llu written=%llu skip=%llu fail=%llu error=%s\n",
   status,cfg.effects,cfg.debug,w,h,data?data->tags.size():0,data?data->version:0,last,ok,skips,fail,api?api->error():"");
 }
 void reset(){
  sunHold={};sunPower=0;night=0;nightKnown=false;
  background.shutdown();materials.reset();glass.reset();hydro.reset();lamps.reset();
  generation=snapshot=sceneVersion=attempt=0;lampCount=0;glowCounts={};invalidate=true;
  api.reset();builder.reset();data=nullptr;w=h=0;ok=skips=fail=frame=last=retry=busy=restarts=0;
  replace=false;immediateMesh=false;urgent=urgentFrames=lastUrgent=lastUrgentEpoch=0;consecutive=0;status="off";cfg={};
 }
};
static SurfaceWorld world;
}
