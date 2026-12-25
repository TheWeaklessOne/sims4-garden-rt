#pragma once
// The order of one frame. Draws of the game feed the captures below, the last
// command list before the interface triggers reconstruct(), Present closes the
// frame and prepares the next one.
#include "config.h"
#include "log.h"
#include "system_info.h"
#include "gather/gather.h"
#include "probe/probe.h"
#include "reconstruction.h"
#include "lod.h"
#include "reflection_map/map.h"
#include "reflection_map/pool.h"
#include "status.h"
#include <memory>

namespace gardenrt {
using Cmd=reshade::api::command_list;
struct Internal {
 bool was=guide::inside;
 Internal(){guide::inside=true;}
 ~Internal(){guide::inside=was;}
};
// This D3D11 discard chain has no waitable-object flag. Limit only the active
// game's device queue, never a global driver setting or another app's device.
struct QueueLimit {
 static constexpr UINT limit=2;
 ComPtr<IDXGIDevice1> dev;
 UINT original=0,current=0;
 HRESULT hr=S_OK;
 bool applied=false;
 void reset(){
  UINT now=0;
  if(dev&&current!=original&&SUCCEEDED(dev->GetMaximumFrameLatency(&now))&&now==current)dev->SetMaximumFrameLatency(original);
  *this={};
 }
 void apply(ID3D11DeviceContext* ctx){
  if(applied)return;
  applied=true;
  ComPtr<ID3D11Device> d;ctx->GetDevice(&d);
  if(!d||FAILED(hr=d.As(&dev))||FAILED(hr=dev->GetMaximumFrameLatency(&original)))return;
  current=original;
  if(limit<original&&SUCCEEDED(hr=dev->SetMaximumFrameLatency(limit)))hr=dev->GetMaximumFrameLatency(&current);
 }
};
static QueueLimit queueLimit;
static Config cfg;
static ConfigFile configFile;
static std::atomic<bool> running=false;
static ts4map::Map waterMap;
static ts4map::Below poolBelow;
static ID3D11Device* gameDevice=nullptr; // borrowed, valid while running
static bool deviceLost=false;
static Watch watch;

// GardenRT next to the game's executable.
static std::wstring folder(){
 wchar_t exe[4096]{};
 std::wstring s=GetModuleFileNameW(nullptr,exe,4096)?exe:L"";
 return s.substr(0,s.find_last_of(L"\\/")+1)+L"GardenRT\\";
}
static void configure(bool first){
 auto c=configFile.read();
 if(!first&&c.mode!=cfg.mode){
  // The size of the scene comes from the game's own files at its start.
  gardenlog::event("config: Mode changes with the installer and a restart of the game");
  c.mode=cfg.mode;
 }
 if(!first&&c==cfg)return;
 cfg=c;
 SurfaceSettings s;
 s.effects=c.rays?7u:0u;s.debug=c.view;
 s.ao=c.occlusion;s.reflection=c.reflections;s.indirect=c.indirect;s.solar=c.sun;
 s.lampStrength=c.lamps;s.emission=c.neon;s.fire=c.fire;s.windows=c.windows;
 if(world.cfg!=s){motion.invalidate();world.cfg=s;}
 lod.offset.store(c.lodBias(),std::memory_order_relaxed);
 logConfig(c);
}
static void init(uint64_t id,bool isVS,UINT hash,const void* bytes,size_t size){
 if(!isVS){poolBelow.init(hash,bytes,size);return;}
 watch.shader(ts4jitter::role(hash)!=0);
 gather::init(hash,bytes,size);
 jitter.init(id,hash,bytes,size);
 ts4screen::initVS(hash,bytes,size);
}
static void erase(uint64_t id){jitter.erase(id);ts4screen::eraseCS(id);}
static void reset(Cmd* c){
 gather::reset(c);ts4probe::reset(c);
 jitter.reset(c);ts4screen::reset(c);source.reset(c);waterMap.reset(c);poolBelow.reset(c);mirrorMotion.reset(c);
 world.glass.resetList(c);world.hydro.resetList(c);world.materials.resetList(c);
}
// The driver took the graphics card away. The game usually dies right after it.
static void checkDevice(){
 if(deviceLost||!gameDevice)return;
 if(const HRESULT hr=gameDevice->GetDeviceRemovedReason();FAILED(hr)){
  deviceLost=true;
  gardenlog::event("problem: the graphics device was removed, reason %08x",unsigned(hr));
 }
}
static void start(const std::wstring& dir,ID3D11Device* device){
 gameDevice=device;deviceLost=false;
 gardenlog::event("start: picture %ux%u",guide::width.load(),guide::height.load());
 configFile={dir+L"garden-rt.ini"};configFile.changed();
 configure(true);
 watch.start();
 gather::configure();
 ts4probe::start(guide::immediate);
 srStart(dir);
 running=true;
}
static void report(FILE* fp);
static void stop(){
 running=false;
 checkDevice();
 watch.close();
 gardenlog::report("stop",report);
 queueLimit.reset();
 ts4probe::stop();gather::shutdown();
 {
  Internal internal;
  srStop();
  waterMap.clear();poolBelow.clear();
  lod.clear();
 }
 gameDevice=nullptr;
 gardenlog::event("stop");
}
static ID3D11DeviceContext* native(Cmd* c){return reinterpret_cast<ID3D11DeviceContext*>(c->get_native());}
static void mapTargets(Cmd* c,uint32_t count,const reshade::api::resource_view* views,reshade::api::resource_view depth){
 if(!running)return;
 if(!views)count=0;
 while(count&&!views[count-1].handle)--count;
 Internal internal;
 waterMap.targets(c,native(c),count,count?reinterpret_cast<ID3D11RenderTargetView*>(views[0].handle):nullptr,
                  reinterpret_cast<ID3D11DepthStencilView*>(depth.handle));
 poolBelow.targets(c,count?reinterpret_cast<ID3D11RenderTargetView*>(views[0].handle):nullptr);
}
static void mapClose(Cmd* c){
 if(!running)return;
 Internal internal;
 waterMap.finish(c,native(c));
}
static bool mapClearColor(Cmd* c,reshade::api::resource_view v,const float value[4],uint32_t,const reshade::api::rect*){
 if(!running||guide::inside||!guide::supported(c->get_device()))return false;
 Internal internal;
 return waterMap.clearColor(native(c),reinterpret_cast<ID3D11RenderTargetView*>(v.handle),value);
}
static bool mapClearDepth(Cmd* c,reshade::api::resource_view v,const float* depth,const uint8_t* stencil,uint32_t,const reshade::api::rect*){
 if(!running||guide::inside||!guide::supported(c->get_device()))return false;
 Internal internal;
 waterMap.clearDepth(native(c),reinterpret_cast<ID3D11DepthStencilView*>(v.handle),depth,stencil);
 return false;
}
static void observe(Cmd* c,uint64_t f,UINT n,UINT i,UINT first,INT base,UINT inst,bool indexed,const guide::DrawInfo& state){
 if(!running)return;
 ts4probe::draw(c,f);
 if(state.main&&!jitter.reflecting(c,native(c),state.vs,state.ps))gather::draw(c,n,i,first,base,inst,indexed);
 ts4screen::draw(c,n,indexed,state.vs,state.ps,state.scene,i);
 Internal internal;
 waterMap.draw(c,native(c),state.ps);poolBelow.draw(c,native(c),state.ps);
}
static void submit(Cmd* c,Cmd* sc,uint64_t f){
 if(!running)return;
 const bool now=c==guide::immediate;
 gather::transfer(c,sc);
 ts4probe::submit(c,sc,f);
 jitter.submit(c,sc,now);
 world.glass.transferList(c,sc,now);
 world.hydro.transferList(c,sc,now);
 world.materials.transferList(c,sc,now);
 source.submit(c,sc);
 srSubmit(c,sc,f);
}
// The draw of the game with the add-on's camera shift, and the small extra
// draws that read the same geometry. True when the game's own call is done.
static bool redraw(Cmd* c,UINT n,UINT i,UINT first,INT base,UINT inst,bool indexed,const guide::DrawInfo& state){
 if(!running)return false;
 const unsigned vs=state.vs,ps=state.ps;uint64_t id=state.id;
 const bool main=state.main;
 auto ctx=native(c);
 const auto plain=[&]{
  if(indexed){
   if(i==1&&!inst)ctx->DrawIndexed(n,first,base);else ctx->DrawIndexedInstanced(n,i,first,base,inst);
  }else if(i==1&&!inst)ctx->Draw(n,first);else ctx->DrawInstanced(n,i,first,inst);
 };
 Internal internal;
 auto shifted=jitter.bind(c,id,vs,ps);
 if(shifted.reflected()){
  if(ts4jitter::Patcher::camera)mirrorMotion.inside(c,ctx);
  // Keep the entire secondary camera native. Returning false here would let
  // the generic material fallback rebind a primary water shader in this pass.
  plain();
  return true;
 }
 if(ts4jitter::Patcher::closing&&shifted)mirrorMotion.close(c,ctx,shifted.constants(),[&]{
  if(indexed)ctx->DrawIndexedInstanced(n,i,first,base,inst);else ctx->DrawInstanced(n,i,first,inst);
 });
 ts4map::Below::Scope below;
 poolBelow.bind(c,ctx,ps,shifted.constants(),below);
 bool gardenWater=false;
 if(shifted)id=shifted.vsId();
 ts4motion::ReplayAfter after(!!shifted,[&]{
  if(!main)return;
  world.materials.draw(ctx,vs,ps,n,i,first,base,inst,indexed,c);
  if(!indexed)return;
  world.glass.draw(ctx,vs,ps,n,i,first,base,inst,c);
  world.hydro.draw(ctx,vs,ps,n,i,first,base,inst,gardenWater,c);
  auto cb=shifted.constants();
  if(ts4motion::detail::skinPair(vs,ps))source.poses(c,n,i,first,base,inst,cb);
  else if(ts4motion::detail::windPair(vs,ps))source.wind(c,n,i,first,base,inst,cb,!!shifted);
  else if(ts4motion::detail::wallPair(vs,ps))source.walls(c,n,i,first,base,inst);
 });
 DetailSamplers::Scoped detailLevel(lod,ctx,vs,ps,!!shifted&&indexed&&main);
 if(!shifted){
  if(main&&!ts4jitter::role(vs))watch.unknown(vs,ps);
  return false;
 }
 if(indexed&&main&&guide::materials.apply(ctx,id,vs,ps,n,i,first,base,inst)){gardenWater=true;return true;}
 plain();
 return true;
}
static gather::Result lastScan;
static void report(FILE* fp){
 const auto l=ts4probe::latest();
 watch.report(fp);
 gardeninfo::memory(gameDevice,fp);
 fprintf(fp,"light valid=%d f=%llu ps=%08x dir=%g,%g,%g color=%g,%g,%g camera=%g,%g,%g z=%ux%ux%u\n",
  l.valid,l.frame,l.ps,l.toLight[0],l.toLight[1],l.toLight[2],l.color[0],l.color[1],l.color[2],
  l.eye[0],l.eye[1],l.eye[2],l.width,l.height,l.samples);
 if(const auto& s=lastScan)fprintf(fp,"gather f=%llu valid=%d idle=%d v=%llu epoch=%llu counters=%zu floors=%zu walls=%zu statics=%zu missing=%u soErrors=%u pending=%u invalid=%u\n",
  s->frame,s->valid,s->idle,s->version,s->epoch,s->counters.size()/9,s->floors.size()/9,
  s->walls.size()/9,s->statics.size()/9,s->stats.missingVS,s->stats.failedSO,s->stats.outstanding,s->stats.invalid);
 gather::report(fp);guide::report(fp);guide::materials.report(fp);
 fprintf(fp,"queue previous=%u current=%u hr=%08x\n",queueLimit.original,queueLimit.current,(unsigned)queueLimit.hr);
 srReport(fp);lod.report(fp);waterMap.report(fp);poolBelow.report(fp);
}
static void present(uint64_t f){
 if(!running||!guide::immediate)return;
 auto ctx=native(guide::immediate);
 gardenlog::frame=f;
 checkDevice();
 // What this frame showed, before anything below changes it.
 const bool rays=world.ok&&world.last==f,dlss=t.accepted&&t.previous==f;
 const char* why=rays?"ok":!world.cfg.effects?"off":!dlss?"no-dlss-frame":
  world.attempt==f&&std::strcmp(world.status,"ok")!=0?world.status:"no-draw";
 const auto news=watch.frame(rays,why,dlss,dlss?"ok":reconstructionSkip(f),world.api?world.api->error():"",ngx?ngx->error():"");
 if(watch.second()&&configFile.changed())configure(false);
 queueLimit.apply(ctx);
 {Internal internal;waterMap.present(ctx,f,true,guide::width.load());
  poolBelow.present(ctx,f,true);
  mirrorMotion.present(ctx,f,true,jitter.mirrors(),t.width,t.height);}
 srPresent(ctx,f,cfg.mode);
 ts4probe::present(f);
 const auto light=ts4probe::latest();
 gather::Options capture;
 capture.enabled=capture.walls=capture.statics=capture.ground=capture.dynamics=capture.radiance=cfg.rays;
 capture.within=60.f; // the ray scene ends 48 m from the camera, rounded to 8 m
 lastScan=gather::present(f,capture);
 world.update(lastScan,f,light);
 if(news)gardenlog::report(news,report);
}
}
