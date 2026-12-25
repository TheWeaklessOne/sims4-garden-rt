#pragma once
#include "screen_scene.h"
#include <atomic>
#include <chrono>
#include <memory>
#include <windows.h>

namespace ts4scene {

// One producer (Present), one CPU consumer. The render thread owns the
// returned arrays until the next update/reset. No D3D object crosses threads.
// A changed snapshot is built by the worker while Present keeps the packet it
// already shows. A replaced packet stays for at most grace Presents and never
// crosses an epoch, a reset or a camera cut. Present itself builds only the
// first packet of a scene, or when that bound expires.
class AsyncScreenBuilder {
 using Key=ScreenBuilder::Key;
 using Serial=std::atomic<uint64_t>;
 static constexpr uint64_t grace=3;
 struct Stamp {
  Key key{};
  uint64_t generation{},anonymousFrame{};
  bool operator==(const Stamp&)const=default;
 };
 struct Metadata {
  Stamp stamp{};
  gather::Camera camera{};
  uint64_t submitted{},job{},sourceFrame{};
  uint64_t order{};   // counts distinct stamps in order of appearance
  uint64_t lineage{}; // which chain of builds assigned the face numbers
 };
 struct Request {
  Metadata info{};
  gather::Result source;
  std::shared_ptr<const ScreenScene> seed; // numbering to continue after an inline build
 };
 struct Packet {
  Metadata info{};
  ScreenScene scene{};
  uint64_t cpuUs{},built{},overwrites{};
  uint32_t removed{},truncated{};
 };
 struct Shared {
  SRWLOCK lock=SRWLOCK_INIT;
  HANDLE wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
  std::atomic<bool> stop{false},ready{false};
  bool retired=false; // protected by lock
  Request pending;
  Packet done;
  std::shared_ptr<Serial> serial;
  ~Shared(){if(wake)CloseHandle(wake);}
 };
 struct Start {std::shared_ptr<Shared> shared;HMODULE module;};
 using Clock=std::chrono::steady_clock;
 static void work(Shared& sh)noexcept{
  ScreenBuilder cpu;
  cpu.share(sh.serial);
  Packet scratch;
  uint64_t built=0,overwrites=0,previousGeneration=0,lineage=0;
  for(;;) {
   // Allow hot unload even if no runtime shutdown callback arrived.
   // The idle worker retires only while holding the submission lock.
   const DWORD why=WaitForSingleObject(sh.wake,8000);
   if(sh.stop.load(std::memory_order_acquire))break;
   Request job;
   AcquireSRWLockExclusive(&sh.lock);
   if(!sh.pending.source&&why!=WAIT_OBJECT_0){
    sh.retired=true;ReleaseSRWLockExclusive(&sh.lock);break;
   }
   std::swap(job,sh.pending);
   ReleaseSRWLockExclusive(&sh.lock);
   if(!job.source)continue;
   const auto start=Clock::now();
   auto& m=job.info;
   if(m.stamp.generation!=previousGeneration){cpu.reset();previousGeneration=m.stamp.generation;}
   try{
    if(m.lineage!=lineage){
     if(job.seed)cpu.resume(*job.seed,m.stamp.key.epoch);else cpu.reset();
     lineage=m.lineage;
    }
    job.seed.reset();
    const auto& base=cpu.process(*job.source,m.stamp.key.radius,m.stamp.key.recover);
    auto& dst=scratch.scene;
    // Rotate three buffers. Allocate room for one full skin stream here,
    // never copy or grow the static prefix in Present.
    const size_t room=(std::min)(ScreenBuilder::maxCombined,base.tags.size()+gather::poseFaces);
    dst.tags.reserve(room);dst.xyz.reserve(room*9);
    dst=base;
   }catch(...){
    cpu.reset();
    scratch.scene.valid=false;scratch.scene.error="async-exception";
    scratch.scene.tags.clear();scratch.scene.xyz.clear();
    scratch.scene.staticTriangles=0;
   }
   scratch.removed=scratch.scene.removed;scratch.truncated=scratch.scene.truncated;
   scratch.info=m;
   scratch.cpuUs=uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count());
   scratch.built=++built;
   job.source.reset();
   if(sh.stop.load(std::memory_order_acquire))break;
   AcquireSRWLockExclusive(&sh.lock);
   if(sh.ready.load(std::memory_order_relaxed))++overwrites;
   scratch.overwrites=overwrites;
   std::swap(scratch,sh.done);
   sh.ready.store(true,std::memory_order_release);
   ReleaseSRWLockExclusive(&sh.lock);
  }
 }
 static DWORD WINAPI entry(void* arg)noexcept{
  HMODULE pin{};
  {
   std::unique_ptr<Start> start(static_cast<Start*>(arg));
   pin=start->module;
   work(*start->shared);
  }
  // Release every C++ object before the atomic module-release/thread-exit.
  if(pin)FreeLibraryAndExitThread(pin,0);
  return 0;
 }
 std::shared_ptr<Shared> shared_;
 HANDLE thread_=nullptr;
 // One version counter for the worker, its successors and the inline builder.
 std::shared_ptr<Serial> serial_=std::make_shared<Serial>(0);
 uint64_t generation_=1,order_{},lineage_{};
 std::array<uint64_t,16> replacedOn_{}; // order%16 -> Present which first saw its successor
 std::shared_ptr<const ScreenScene> seed_;
 Stamp current_{},lastRequested_{},failed_{};
 Packet front_;
 const char* failure_=nullptr;
 uint64_t firstSeen_{},lastFrame_{},poseKey_{},nextJob_{};
 std::array<float,4> poseClip_{};
 gather::Camera lastCamera_{};
 uint64_t lastEpoch_{};
 bool previous_=false,haveRequest_=false,moving_=false,draining_=false,inlineBuild_=false;
 ScreenScene invalid_;
public:
 struct Stats {
  uint64_t starts{},submissions{},built{},replaced{},overwritten{},published{},rejected{};
  uint64_t waiting{},held{},contentions{},cuts{},errors{},maxLag{},maxUs{},lastUs{},poseDrops{},timeouts{},direct{};
  // Inline builds by cause: first packet of a scene, bound expired, view too far.
  uint64_t directFirst{},directLate{},directView{};
  std::array<uint64_t,grace+1> lag{}; // Presents from a new snapshot to its packet
 };
private:
 Stats counters_{};
 uint64_t next()noexcept{return serial_->fetch_add(1,std::memory_order_relaxed)+1;}
 bool launch(){
  auto s=std::make_shared<Shared>();
  if(!s->wake)return false;
  s->serial=serial_;
  // A new thread has no face numbering. Let it continue the visible one.
  if(front_.scene.valid&&!seed_){
   const auto& f=front_.scene;
   auto prior=std::make_shared<ScreenScene>();
   prior->tags.assign(f.tags.begin(),f.tags.begin()+f.staticTriangles);
   prior->xyz.assign(f.xyz.begin(),f.xyz.begin()+size_t(f.staticTriangles)*9);
   prior->staticTriangles=f.staticTriangles;prior->staticVersion=f.staticVersion;prior->valid=true;
   seed_=std::move(prior);
  }
  ++lineage_;
  auto init=std::make_unique<Start>();
  init->shared=s;
  // Hold a real module reference only for the worker lifetime. A module
  // loaded as an executable needs no extra reference.
  static const wchar_t anchor=L'X';
  HMODULE module{};
  if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         &anchor,&module))return false;
  if(module!=GetModuleHandleW(nullptr)&&
     !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,&anchor,&init->module))return false;
  Start* ctx=init.release();
  thread_=CreateThread(nullptr,0,entry,ctx,0,nullptr);
  if(!thread_) {
   if(ctx->module)FreeLibrary(ctx->module);
   delete ctx;return false;
  }
  shared_=std::move(s);
  ++counters_.starts;haveRequest_=false;
  return true;
 }
 void close(bool wait)noexcept{
  if(!shared_)return;
  shared_->stop.store(true,std::memory_order_release);
  SetEvent(shared_->wake);
  if(wait&&WaitForSingleObject(thread_,200)!=WAIT_OBJECT_0){
   ++counters_.timeouts;draining_=true;return;
  }
  CloseHandle(thread_);thread_=nullptr;
  shared_.reset();haveRequest_=draining_=false;
 }
 void invalidate()noexcept {
  ++generation_;previous_=haveRequest_=moving_=false;
  front_.scene.valid=false;failure_=nullptr;
  current_={};seed_.reset();
 }
 const ScreenScene& missing(const char* message)noexcept {
  invalid_.error=message;return invalid_;
 }
 // Presents since this packet stopped being the latest one, or the full
 // bound when its successor is no longer known.
 uint64_t overdue(uint64_t order,uint64_t f)const noexcept{
  if(order==order_)return 0;
  if(order>order_||order_-order>=replacedOn_.size())return grace;
  const auto since=replacedOn_[order%replacedOn_.size()];
  return f>=since?f-since:grace;
 }
 // World-space geometry stays usable for a few Presents only from about the
 // same viewpoint. The epoch and every explicit reset change the generation.
 static bool sameView(const Metadata& p,const Metadata& now)noexcept{
  return p.stamp.generation==now.stamp.generation&&p.stamp.key.epoch==now.stamp.key.epoch&&
         p.stamp.key.radius==now.stamp.key.radius&&now.stamp.key.version&&p.stamp.key.version&&
         p.sourceFrame<=now.sourceFrame&&
         (gather::detail::steadyView(p.camera,now.camera)||!gather::detail::cameraCut(p.camera,now.camera));
 }
 bool canHold(const Metadata& now)const noexcept{
  return front_.scene.valid&&overdue(front_.info.order,now.submitted)<grace&&sameView(front_.info,now);
 }
 void updateCounts(const ScreenScene& scene,uint32_t removed,uint32_t truncated)noexcept{
  front_.removed=removed;front_.truncated=truncated;
  front_.scene.donors=scene.donors;front_.scene.restored=scene.restored;
  front_.scene.duplicates=scene.duplicates;
  front_.scene.paintedFloors=scene.paintedFloors;front_.scene.paintedWalls=scene.paintedWalls;
  front_.scene.colorConflicts=scene.colorConflicts;
 }
 void shown(uint64_t lag)noexcept{
  ++counters_.published;
  counters_.maxLag=(std::max)(counters_.maxLag,lag);
  ++counters_.lag[(std::min)(lag,grace)];
 }
 bool buildNow(ScreenBuilder& cpu,const gather::Snapshot& source,const Metadata& now){
  // Last resort. Continue the numbering of the visible packet, then hand the
  // result to the worker, so its next build keeps the same faces and probes.
  ++counters_.direct;
  if(!front_.scene.valid)++counters_.directFirst;
  else if(sameView(front_.info,now))++counters_.directLate;
  else ++counters_.directView;
  cpu.share(serial_);
  if(front_.scene.valid)cpu.resume(front_.scene,now.stamp.key.epoch);else cpu.reset();
  const auto& base=cpu.process(source,now.stamp.key.radius,now.stamp.key.recover);
  inlineBuild_=true;
  if(!base.valid){invalidate();++counters_.errors;return false;}
  if(!front_.scene.valid||front_.scene.staticVersion!=base.staticVersion){
   auto& dest=front_.scene;
   const auto room=(std::min)(ScreenBuilder::maxCombined,base.tags.size()+gather::poseFaces);
   dest.tags.reserve(room);dest.xyz.reserve(room*9);
   dest=base;
   moving_=false;
  }
  updateCounts(base,base.removed,base.truncated);
  front_.info=now;failure_=nullptr;
  shown(now.submitted-firstSeen_);
  seed_=std::make_shared<const ScreenScene>(cpu.take());
  ++lineage_;
  return true;
 }
 void accept(Packet& completed,const Metadata& now)noexcept {
  const bool exact=completed.info.stamp==now.stamp;
  counters_.built=completed.built;counters_.overwritten=completed.overwrites;
  counters_.lastUs=completed.cpuUs;
  counters_.maxUs=(std::max)(counters_.maxUs,completed.cpuUs);
  // An older result still helps when it is newer than the visible packet:
  // it brings the picture closer and starts its own, equally short bound.
  if((front_.scene.valid&&front_.info.stamp==now.stamp)||completed.info.lineage!=lineage_||
     completed.info.stamp.generation!=generation_||
     (!exact&&(!completed.scene.valid||!sameView(completed.info,now)||
       overdue(completed.info.order,now.submitted)>=grace||
       (front_.scene.valid&&completed.info.order<=front_.info.order)))) {
   ++counters_.rejected;return;
  }
  if(!completed.scene.valid){
   ++counters_.errors;
   failed_=completed.info.stamp;failure_=completed.scene.error;
   haveRequest_=false;return;
  }
  failure_=nullptr;
  const auto lag=now.submitted-completed.info.submitted;
  if(front_.scene.valid&&front_.scene.staticVersion==completed.scene.staticVersion){
   // Static geometry is identical. Preserve the current pose and its ID.
   front_.info=completed.info;
   updateCounts(completed.scene,completed.removed,completed.truncated);
  }else{
   std::swap(front_,completed);
   moving_=false;
  }
  if(exact)front_.info.order=order_;
  shown(lag);
 }
 bool wants(const Stamp& key)const noexcept{
  return !(failure_&&failed_==key)&&!(front_.scene.valid&&front_.info.stamp==key)&&
         !(haveRequest_&&lastRequested_==key);
 }
 // The worker holds this lock only to swap a few pointers.
 static bool enter(SRWLOCK& lock)noexcept{
  for(unsigned i=0;i<64;++i){
   if(TryAcquireSRWLockExclusive(&lock))return true;
   YieldProcessor();
  }
  return false;
 }
 void exchange(const gather::Result& source,const Metadata& now,bool inlineAllowed) {
  if(draining_){
   if(WaitForSingleObject(thread_,0)!=WAIT_OBJECT_0)return;
   close(false);
  }
  // Without a visible packet the caller builds this snapshot itself.
  const auto useful=[&]{return wants(now.stamp)&&(!inlineAllowed||canHold(now));};
  if(!useful()&&(!shared_||!shared_->ready.load(std::memory_order_acquire)))return;
  if(!shared_&&!launch()){++counters_.errors;return;}
  auto& state=*shared_;
  if(!enter(state.lock)){++counters_.contentions;return;}
  if(state.ready.load(std::memory_order_relaxed)){
   if(state.done.info.job==nextJob_)haveRequest_=false;
   accept(state.done,now);
   state.ready.store(false,std::memory_order_release);
  }
  if(state.retired) {
   ReleaseSRWLockExclusive(&state.lock);
   // Probe only. If the thread is still releasing its module reference
   // try next Present rather than waiting here or starting a second one.
   if(WaitForSingleObject(thread_,0)==WAIT_OBJECT_0)close(false);
   return;
  }
  Request old;
  const bool submit=useful();
  if(submit){
   if(state.pending.source)++counters_.replaced;
   std::swap(old,state.pending);
   state.pending.info=now;
   state.pending.info.job=++nextJob_;
   state.pending.info.lineage=lineage_;
   state.pending.source=source;
   state.pending.seed=seed_?std::move(seed_):old.info.lineage==lineage_?std::move(old.seed):nullptr;
   seed_.reset();
   lastRequested_=now.stamp;haveRequest_=true;
   ++counters_.submissions;
  }
  ReleaseSRWLockExclusive(&state.lock);
  if(submit)SetEvent(state.wake);
 }
 const ScreenScene& pose(const gather::Snapshot& source,const gather::Snapshot* moving,uint64_t f) {
  auto& dest=front_.scene;
  auto* p=detail::moving(source,moving);
  // A verified, unchanged pose can retain its original capture time for
  // stillPosePeriod (<=30) plus four readback frames. The sampler itself
  // invalidates any pose not backed by a current proof after four frames.
  if(p&&!currentPose(source,*p,f)){
   p=nullptr;++counters_.poseDrops;
  }
  const uint64_t id=p?(p->version?p->version:p->frame):0;
  const auto box=front_.info.stamp.key.clipBox();
  if(moving_&&p&&id&&id==poseKey_&&poseClip_==box)return dest;
  dest.removed=front_.removed;dest.truncated=front_.truncated;
  if(p)ScreenBuilder::replacePose(dest,front_.info.stamp.key,p->dynamics);
  else {
   dest.tags.resize(dest.staticTriangles);
   dest.xyz.resize(size_t(dest.staticTriangles)*9);
  }
  if(p||moving_)dest.version=next();
  moving_=p!=nullptr;poseKey_=id;poseClip_=box;
  return dest;
 }
public:
 static bool currentSource(const gather::Result& s,uint64_t f)noexcept{
  return s&&s->valid&&!s->idle&&s->frame<=f&&f-s->frame<=640;
 }
 static bool currentPose(const gather::Snapshot& source,const gather::Snapshot& p,uint64_t f)noexcept{
  return p.valid&&!p.idle&&p.epoch==source.epoch&&p.frame<=f&&f-p.frame<=34&&
         p.dynamics.size()%9==0&&p.dynamics.size()/9<=gather::poseFaces&&
         (gather::detail::steadyView(p.camera,source.camera)||!gather::detail::cameraCut(p.camera,source.camera));
 }
 AsyncScreenBuilder()=default;
 ~AsyncScreenBuilder()noexcept{close(false);}
 AsyncScreenBuilder(const AsyncScreenBuilder&)=delete;
 AsyncScreenBuilder& operator=(const AsyncScreenBuilder&)=delete;
 // Call from Present, never a loader callback. Snapshot is immutable. No
 // reference to 'moving' survives this call. One queued job replaces another.
 // 'immediate' is scratch space for an inline build. Without it the result is
 // missing until the first packet arrives, or once the bound has expired.
 const ScreenScene& update(const gather::Result& s,uint64_t f,float radius=48.f,
                           const gather::Snapshot* moving=nullptr,bool recover=false,
                           ScreenBuilder* immediate=nullptr)noexcept{
  try {
   inlineBuild_=false;
   if(!currentSource(s,f)){invalidate();return missing("async-capture");}
   Metadata now;
   detail::Key room{};
   if(const auto why=ScreenBuilder::describe(*s,radius,recover,now.stamp.key,room)){
    invalidate();return missing(why);
   }
   if(previous_&&(f<lastFrame_||s->epoch!=lastEpoch_||
      (!gather::detail::steadyView(s->camera,lastCamera_)&&
        gather::detail::cameraCut(s->camera,lastCamera_)))){
    invalidate();++counters_.cuts;
   }
   previous_=true;lastFrame_=f;lastEpoch_=s->epoch;lastCamera_=s->camera;
   now.stamp.generation=generation_;
   now.stamp.anonymousFrame=s->version?0:s->frame;
   now.camera=s->camera;now.submitted=f;now.sourceFrame=s->frame;
   if(!(current_==now.stamp)){
    replacedOn_[order_%replacedOn_.size()]=f;
    ++order_;current_=now.stamp;firstSeen_=f;
   }
   now.order=order_;
   exchange(s,now,immediate!=nullptr);
   if(front_.scene.valid&&front_.info.stamp==now.stamp){
    front_.info.camera=now.camera;front_.info.sourceFrame=now.sourceFrame;
    front_.info.order=order_;
   } else if(canHold(now)){
    ++counters_.held;
   } else if(failure_&&failed_==now.stamp){
    front_.scene.valid=false;return missing(failure_);
   } else if(immediate){
    if(!buildNow(*immediate,*s,now))return missing("async-inline");
   } else {
    ++counters_.waiting;return missing("async-pending");
   }
   return pose(*s,moving,f);
  }catch(...){invalidate();++counters_.errors;return missing("async-exception");}
 }
 // No wait, including in the destructor. A stopped runtime calls shutdown
 // explicitly from its normal teardown thread, never while holding loader lock.
 void reset()noexcept{invalidate();counters_={};}
 void shutdown()noexcept{invalidate();close(true);front_=Packet{};}
 const Stats& stats()const noexcept{return counters_;}
 bool builtInline()const noexcept{return inlineBuild_;}
 void report(FILE* fp)const noexcept{
  if(!fp)return;
  const auto& c=counters_;
  std::fprintf(fp,"asyncScene starts=%llu queued=%llu built=%llu published=%llu replaced=%llu overwritten=%llu rejected=%llu waiting=%llu held=%llu contention=%llu cuts=%llu errors=%llu lagMax=%llu cpuLastUs=%llu cpuMaxUs=%llu poseDrop=%llu timeouts=%llu",
    (unsigned long long)c.starts,(unsigned long long)c.submissions,(unsigned long long)c.built,
    (unsigned long long)c.published,(unsigned long long)c.replaced,(unsigned long long)c.overwritten,
    (unsigned long long)c.rejected,(unsigned long long)c.waiting,(unsigned long long)c.held,
    (unsigned long long)c.contentions,(unsigned long long)c.cuts,(unsigned long long)c.errors,
    (unsigned long long)c.maxLag,(unsigned long long)c.lastUs,(unsigned long long)c.maxUs,
    (unsigned long long)c.poseDrops,(unsigned long long)c.timeouts);
  std::fprintf(fp," direct=%llu first=%llu late=%llu view=%llu lag=%llu/%llu/%llu/%llu\n",
    (unsigned long long)c.direct,(unsigned long long)c.directFirst,(unsigned long long)c.directLate,
    (unsigned long long)c.directView,(unsigned long long)c.lag[0],(unsigned long long)c.lag[1],
    (unsigned long long)c.lag[2],(unsigned long long)c.lag[3]);
 }
};
} // namespace ts4scene
