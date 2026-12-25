#pragma once
// DLSS or DLAA in place of the anti-aliasing of the game.
#include "config.h"
#include "ngx/backend.h"
#include "motion/motion.h"
#include "motion/source.h"
#include "jitter/jitter.h"
#include "screen/screen.h"
#include "surface.h"
#include "reflection_motion/resolve.h"
#include "reflection_map/mirror_motion.h"
#include "motion/reveal.h"

namespace gardenrt {
static ts4jitter::Patcher jitter;
static ts4motion::Source source;
static ts4motion::Motion motion;
static ts4reflection::Resolve reflected;
static ts4mirror::Motion mirrorMotion;
static std::unique_ptr<ts4ngx::Backend> ngx;
struct Temporal {
 uint64_t attemptedFrame=~uint64_t{};
 uint64_t accepted{},rejected{},resets{},previous{},retry{},attempts{},jitterRetry{};
 float x{},y{};
 UINT width{},height{},phase{},run{};
 Mode mode=Mode::DLAA;
 bool on{},ready{},loaded{},created{}; // on after the first Present
 const char* status="starting";
 const char* reason=""; // of the last failure, stays while the next try waits
 unsigned notes=0;
 std::wstring dir;
};
static Temporal t;
static ts4reveal::Reveal reveal;
static float halton(unsigned i,unsigned b){
 float factor=1,sum=0;
 while(i){factor/=float(b);sum+=factor*float(i%b);i/=b;}
 return sum-.5f;
}
static void srStart(const std::wstring& dir){
 t={};t.dir=dir;
 source.clear(); // drop what a late recorder of the previous session left
 ts4screen::start(guide::immediate,guide::width.load(),guide::height.load());
}
static void srStop(){
 reveal={};
 ts4screen::stop();
 world.reset();
 reflected.clear();mirrorMotion.clear();
 motion.clear();source.clear();jitter.stop();
 ngx.reset(); // one bounded wait, unfinished GPU work is kept and polled later
 t={};
}
static ID3D11ShaderResourceView* reconstruct(const ts4screen::Input& x){
 t.attemptedFrame=x.frame;
 auto fail=[&](const char* reason,unsigned delay=0,const char* text="")->ID3D11ShaderResourceView*{
  motion.invalidate();t.retry=x.frame+delay;t.status=reason;++t.rejected;
  // At once, the game may not live long enough for the status to settle.
  if(delay&&std::strcmp(t.reason,reason)!=0&&t.notes++<20)
   gardenlog::event("DLSS failed: %s%s%s, next try in %u frames",reason,text[0]?", ":"",text,delay);
  t.reason=reason;
  return nullptr;
 };
 if(x.frame<t.retry){t.status=t.reason;return nullptr;}
 if(!t.on)return nullptr;
 ++t.attempts;
 if(x.width<640||x.height<360||x.width>x.outWidth||x.height>x.outHeight)return fail("dimensions");
 // The installer sets the size of the scene and Mode together.
 if((t.mode==Mode::DLAA)!=(x.width==x.outWidth&&x.height==x.outHeight))return fail("scene-size-does-not-fit-mode");
 auto s=source.peek(x.width,x.height,x.depth);
 if(!s.valid)return fail("votes");
 if(s.samples!=1)return fail("msaa");
 if(!t.ready)return fail("jitter-not-ready",120);
 if((t.run>2||t.x!=0||t.y!=0)&&!jitter.stable())
  return fail("jitter-missing",120);
 if(!t.loaded){
  ComPtr<ID3D11Device> d;x.ctx->GetDevice(&d);
  if(!ngx)ngx=std::make_unique<ts4ngx::Backend>();
  if(!ngx->init(d.Get(),t.dir.c_str(),(t.dir+L"logs").c_str()))return fail("ngx-init",ts4ngx::Backend::pending()?30:1800,ngx->error());
  t.loaded=true;
 }
 bool reversed=s.cam[31]>0;
 const auto mode=t.mode==Mode::DLAA?ts4ngx::Mode::DLAA:t.mode==Mode::Quality?ts4ngx::Mode::Quality:ts4ngx::Mode::Balanced;
 auto c=ngx->current();
 bool create=!t.created||c.mode!=mode||c.reversedZ!=reversed||
             c.inputW!=x.width||c.inputH!=x.height||c.outW!=x.outWidth||c.outH!=x.outHeight;
 if(create){
  t.created=false;
  if(!ngx->create({mode,x.outWidth,x.outHeight,reversed,x.width,x.height}))return fail("ngx-create",300,ngx->error());
  t.created=true;motion.invalidate();t.run=0;
 }
 auto depth=source.resolve(x.ctx,s);
 if(!depth)return fail("depth");
 bool actor=false;
 // Own the view until the end of this function. Any recorder may retire
 // the private target as soon as the call returns.
 const auto skinView=source.skin(x.ctx,s,&actor);
 auto* skin=skinView.Get();
 auto walls=source.wallDepth(x.ctx,s);
 auto m=motion.prepare(x.ctx,x.frame,s.cam.data(),depth,t.x,t.y,create||s.change||t.run<=2,skin,walls);
 if(!m.valid)return fail("motion");
 auto color=x.color;
 world.invalidate=world.invalidate||m.reset;
 auto lit=world.render(x,depth,s.cam.data(),t.x,t.y);
 if(lit)color=world.api->texture();
 auto witness=lit&&!world.cfg.debug ? world.api->reflectionMotion() : nullptr;
 auto motionInput=reflected.apply(x.ctx,x.frame,s.cam.data(),t.x,t.y,m,witness,world.generation);
 motionInput=mirrorMotion.apply(x.ctx,x.frame,s.cam.data(),t.x,t.y,m,motionInput);
 if(!ngx->evaluate(x.ctx,{color,m.depth,motionInput,t.x,t.y,m.reset}))return fail("ngx-eval",90,ngx->error());
 auto resolved=ngx->srv();
 if(!world.cfg.debug)
  resolved=reveal.apply(x.ctx,x.frame,skin,m.depthSRV,m.mvSRV,lit,resolved,x.width,x.height,x.outWidth,x.outHeight,t.x,t.y,m.reversed,m.reset,actor);
 if(x.material&&lit&&(world.cfg.effects&2u)&&!world.cfg.debug){
  double a{},b{};
  if(auto* guideView=world.api->materialGuide();guideView&&ts4motion::detail::projection(s.cam.data(),a,b)){
   auto& g=*x.material;
   g.lit=lit;g.current=guideView;g.velocity=m.mvSRV;g.depth=m.depthSRV;
   g.glass=world.api->glassGuide();g.hydro=world.api->hydroGuide();
   g.epoch=world.generation;g.x=t.x;g.y=t.y;g.a=float(a);g.b=float(b);g.cut=m.reset;
   std::copy_n(s.cam.data(),3,g.view.begin());
   std::copy_n(s.cam.data()+20,16,g.view.begin()+3);
  }
 }
 if(m.reset)++t.resets;
 t.width=x.width;t.height=x.height;
 t.status="ok";t.reason="";
 return resolved;
}
static void srSubmit(reshade::api::command_list* c,reshade::api::command_list* sc,uint64_t f){
 if(ts4screen::submit(c,sc,f,reconstruct)){
  ++t.accepted;t.previous=f;++t.run;
 }
}
static const char* reconstructionSkip(uint64_t f){
 return ts4screen::missed(f,t.attemptedFrame==f&&std::strcmp(t.status,"ok")!=0?t.status:nullptr);
}
static void srPresent(ID3D11DeviceContext* ctx,uint64_t f,Mode mode){
 if(t.on&&t.previous!=f)t.status=reconstructionSkip(f);
 ts4screen::present();
 const bool inside=guide::inside;
 guide::inside=true;
 const bool rays=world.cfg.effects!=0;
 // Wet ground, shading normals and stock SSAO come from the same packed
 // replay as the sun term. Turning the extra sun off must not drop them.
 world.materials.present(ctx,rays,rays,true,world.lampCount>0||world.cfg.emission>0||world.fireCount>0);
 world.glass.present(ctx,rays);
 world.hydro.present(ctx,rays,rays);
 source.finish(ctx);
 if(!t.ready&&f>=t.jitterRetry){
  t.ready=jitter.start(ctx);t.jitterRetry=f+120;
  if(t.ready)t.retry=0;
 }
 const bool transition=!t.on||t.mode!=mode;
 t.on=true;t.mode=mode;
 if(transition){t.retry=0;motion.invalidate();}
 if(transition||t.previous!=f||!t.width){
  if(t.ready)jitter.phase(ctx,0,0,0,0,false);
  t.x=t.y=0;t.phase=0;t.run=0;
 }else if(t.ready){
  int period=(std::clamp)(int(std::lround(8.f*float(guide::width)*float(guide::width)/(float(t.width)*float(t.width)))),8,64);
  if(t.run<=2||!jitter.stable())t.x=t.y=0;
  else{
   t.phase=t.phase%period+1;t.x=halton(t.phase,2);t.y=halton(t.phase,3);
  }
  if(!jitter.phase(ctx,t.width,t.height,t.x,t.y,true,guide::width.load(),guide::height.load())){t.x=t.y=0;t.status="no-jitter";motion.invalidate();}
 }
 guide::inside=inside;
}
static void srReport(FILE* f){
 fprintf(f,"reveal frames=%llu skip=%llu fail=%llu hr=%08lx empty=%llu\n",reveal.frames,reveal.skips,reveal.fails,reveal.code(),reveal.empty);
 fprintf(f,"reconstruct mode=%d status=%s attempts=%llu ok=%llu fail=%llu reset=%llu last=%llu run=%u size=%ux%u jitter=%.4f,%.4f motion=%s\n",
  int(t.mode),t.status,t.attempts,t.accepted,t.rejected,t.resets,t.previous,t.run,t.width,t.height,t.x,t.y,motion.error());
 ts4screen::report(f);source.report(f);jitter.report(f);
 world.report(f);
 reflected.report(f);mirrorMotion.report(f);
 if(ngx)ngx->report(f);
}
}
