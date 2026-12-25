#pragma once
// World-space triangles of what the game draws, read back every few frames.
// Include after frame/guide.h at global scope.
#include "sampler.h"
namespace gather {
namespace detail {
static Sampler sampler;
static Sampler animation{true};
struct Guard {
 bool previous=guide::inside;
 Guard(){guide::inside=true;}
 ~Guard(){guide::inside=previous;}
};
} // namespace detail
inline void init(unsigned vs,const void* bytes,size_t size){
 if(detail::classify(vs,0).kind==detail::Kind::Dynamic)detail::animation.init(vs,bytes,size);
 else detail::sampler.init(vs,bytes,size);
}
inline void configure(){
 detail::sampler.configure();
 detail::animation.configure();
}
[[nodiscard]] inline Result moving(){return detail::animation.active()?detail::animation.latest():Result{};}
inline void report(FILE* fp){
 const auto world=detail::sampler.diagnostics();
 const auto x=detail::animation.diagnostics();
 world.print(fp);
 if(fp)std::fprintf(fp,"samplerContention staticTimeouts=%llu movingTimeouts=%llu staticResets=%llu movingResets=%llu\n",
   detail::sampler.timeouts(),detail::animation.timeouts(),world.contention,x.contention);
 auto s=moving();
 if(s&&fp) {
  std::fprintf(fp,"movingCut input=%u kept=%u missing=%u\n",
    s->stats.poseCutInput,s->stats.poseCutKept,s->stats.poseCutMiss);
 std::fprintf(fp,"movingCrowd groups=%llu kept=%llu hidden=%llu trimmed=%llu switches=%llu floor=%llu partial=%llu decodeUs=%llu\n",
   x.crowdGroups,x.crowdKept,x.crowdHidden,x.crowdTrimmed,x.crowdSwitches,x.crowdFloor,x.crowdPartial,
   x.decodeJobs?x.decodeUs/x.decodeJobs:0);
  std::fprintf(fp,"moving frame=%llu epoch=%llu version=%llu valid=%d tri=%zu age=%u bytes=%u frames=%llu validFrames=%llu queued=%llu ready=%llu dropped=%llu invalid=%llu waits=%u\n",
    s->frame,s->epoch,s->version,int(s->valid),s->dynamics.size()/9,s->stats.age,s->stats.readBytes,
    x.frames,x.ok,x.queue,x.ready,x.failed,x.invalid,s->stats.waits);
  std::fprintf(fp,"movingHealth absentWithDraw=%llu ageEvicted=%llu deadline=%llu fresh=%llu noDraw=%llu\n",
    x.poseAbsent,x.poseOld,x.deadline,x.poseFresh,x.empty);
  std::fprintf(fp,"movingRing flying=%u peak=%llu waiting=%llu full=%llu displaced=%llu drained=%llu aborted=%llu replayed=%llu readyAge=%llu/%llu/%llu/%llu shownAge=%llu/%llu/%llu/%llu\n",
    x.poseFlying,x.poseHigh,x.poseWaiting,x.poseFull,x.poseDisplaced,x.poseDrained,x.poseAborted,x.poseReplayed,
    x.poseReadyAge[1],x.poseReadyAge[2],x.poseReadyAge[3],x.poseReadyAge[4],
    x.poseShownAge[1],x.poseShownAge[2],x.poseShownAge[3],x.poseShownAge[4]);
 }
}
inline void shutdown(){detail::sampler.shutdown();detail::animation.shutdown();}
inline void reset(reshade::api::command_list* c){
 if(guide::inside)return;
 detail::sampler.reset(c);
 detail::animation.reset(c);
}
inline void transfer(reshade::api::command_list* c,reshade::api::command_list* sc){
 if(!guide::run||guide::inside)return;
 const bool execute=c==guide::immediate;
 // A recorder started before disabling capture may finish while inactive.
 if(!execute||detail::sampler.active()){
  detail::sampler.transfer(c,sc,execute,execute?reinterpret_cast<ID3D11DeviceContext*>(c->get_native()):nullptr);
 }
 if(!execute||detail::animation.active())
  detail::animation.transfer(c,sc,execute);
}
inline void draw(reshade::api::command_list* c,UINT n,UINT instances,UINT first,int base,UINT start,bool indexed){
 if(!detail::sampler.active()||guide::inside||!guide::run||!n||!instances)return;
 detail::Draw d{};
 bool dynamic=false;
 {
  std::lock_guard lock(guide::mx);
  const auto it=guide::ctxs.find(c);
  if(it==guide::ctxs.end())return;
  const auto& s=it->second;
  if(!s.scene||!s.armed||!s.z||!s.cb2)return;
  auto type=detail::classify(s.vs,s.ps);
  if(type.kind==detail::Kind::None||type.ps!=s.ps)return;
  dynamic=type.kind==detail::Kind::Dynamic;
  if(!(dynamic?detail::animation:detail::sampler).wants(type.kind))return;
  const auto cam=guide::cameras.find(s.cb2);
  d={s.vs,s.ps,n,instances,first,base,start,indexed,s.vsId,s.z.Get(),
     cam==guide::cameras.end()?Camera{}:cam->second,s.cb2};
 }
 detail::Guard inside;
 auto ctx=reinterpret_cast<ID3D11DeviceContext*>(c->get_native());
 (dynamic?detail::animation:detail::sampler).record(c,c==guide::immediate,ctx,d);
}
// Run before guide::render clears its execution-ordered ballot.
[[nodiscard]] inline Result present(uint64_t frame,Options options) {
 detail::Main main{};
 ID3D11DeviceContext* ctx=nullptr;
 if(guide::run&&guide::immediate&&options.enabled){
  std::lock_guard lock(guide::mx);
  unsigned best=0;
  for(const auto& [key,vote]:guide::votes)if(vote.count>best){
   best=vote.count;main.cam=vote.cam;main.z=vote.z.Get();main.cb2=vote.cb2;
  }
  ctx=reinterpret_cast<ID3D11DeviceContext*>(guide::immediate->get_native());
 }
 detail::Guard inside;
 const auto dynamic=options.enabled&&options.dynamics;
 options.dynamics=false;
 auto s=detail::sampler.present(ctx,main,frame,options);
 if(dynamic||detail::animation.active()) {
  Options movingOptions{};
  movingOptions.enabled=dynamic&&s&&s->valid;
  movingOptions.period=1;movingOptions.stationaryPeriod=0;movingOptions.parts=1;
  movingOptions.dynamics=true;
  detail::animation.present(ctx,main,frame,movingOptions,s?s->epoch:0);
 }
 return s;
}
} // namespace gather
