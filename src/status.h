#pragma once
// Turns the state of every frame into the few lines a reader wants to see:
// changes that last, the speed, and full counters now and then.
#include "log.h"
#include "ordinary_shaders.h"
#include <array>
#include <atomic>
#include <cstring>
#include <string>

namespace gardenrt {
class Watch {
 // Menus and loading screens switch states for single frames.
 static constexpr unsigned settle=30;
 struct Track {
  std::string shown,candidate;unsigned held=0;
  bool change(const char* now){
   if(shown==now){held=0;return false;}
   if(candidate!=now){candidate=now;held=0;}
   if(++held<settle)return false;
   shown=candidate;held=0;return true;
  }
 };
 Track rays_,dlss_;
 std::atomic<unsigned> shaders_{},known_{};
 std::array<std::atomic<uint64_t>,96> strange_{}; // vertex and pixel shader
 LARGE_INTEGER rate_{},last_{},begin_{},window_{};
 unsigned long long frames_=0,rayFrames_=0,dlssFrames_=0;
 unsigned slow_=0;float worst_=0;
 unsigned long long shownFrames_=0;
 float fps_=0,shownWorst_=0;unsigned shownSlow_=0;
 float rayShare_=0,dlssShare_=0;
 double nextReport_=0,lastReport_=-1000,nextSecond_=0;
 bool tick_=false,named_=false;
 void close(const LARGE_INTEGER& now){
  const double span=since(window_,now);
  fps_=span>0?float(double(frames_)/span):0;shownFrames_=frames_;shownWorst_=worst_;shownSlow_=slow_;
  rayShare_=frames_?float(rayFrames_)/float(frames_):0;dlssShare_=frames_?float(dlssFrames_)/float(frames_):0;
  frames_=rayFrames_=dlssFrames_=0;worst_=0;slow_=0;window_=now;
 }
 double since(const LARGE_INTEGER& a,const LARGE_INTEGER& b) const {return double(b.QuadPart-a.QuadPart)/double(rate_.QuadPart);}
public:
 void shader(bool known){++shaders_;if(known)++known_;}
 // A draw of the scene with a vertex shader the mod does not know, from any thread.
 void unknown(unsigned vs,unsigned ps){
  const uint64_t pair=uint64_t(vs)<<32|ps;
  if(ordinary(pair))return;
  for(auto& s:strange_){
   uint64_t was=s.load(std::memory_order_relaxed);
   if(was==pair||(!was&&s.compare_exchange_strong(was,pair))||was==pair)return;
  }
 }
 void start(){
  rays_={};dlss_={};
  QueryPerformanceFrequency(&rate_);QueryPerformanceCounter(&begin_);last_=window_=begin_;
  frames_=rayFrames_=dlssFrames_=0;slow_=0;worst_=0;nextReport_=10;lastReport_=-1000;nextSecond_=1;tick_=named_=false;
 }
 bool second() const {return tick_;}
 // Reason for a full report, or null.
 const char* frame(bool rays,const char* raysWhy,bool dlss,const char* dlssWhy,const char* raysError,const char* dlssError){
  LARGE_INTEGER now;QueryPerformanceCounter(&now);
  const float ms=float(1000*since(last_,now));last_=now;
  const double age=since(begin_,now);
  ++frames_;rayFrames_+=rays;dlssFrames_+=dlss;
  if(ms>worst_)worst_=ms;
  if(ms>50)++slow_;
  tick_=age>=nextSecond_;
  if(tick_)nextSecond_=age+1;
  bool trouble=false;
  if(rays_.change(raysWhy)){
   gardenlog::event("ray tracing: %s%s%s",raysWhy,!rays&&raysError[0]?", ":"",!rays?raysError:"");
   trouble=!rays;
  }
  if(dlss_.change(dlssWhy)){
   gardenlog::event("DLSS: %s%s%s",dlssWhy,!dlss&&dlssError[0]?", ":"",!dlss?dlssError:"");
   trouble=trouble||!dlss;
  }
  if(!named_&&age>30){named_=true;gardeninfo::modules();}
  const bool planned=age>=nextReport_;
  if(!planned&&!(trouble&&age-lastReport_>15))return nullptr;
  close(now);
  lastReport_=age;
  if(planned)nextReport_=age<60?age+20:age+60;
  return planned?"regular":"state changed";
 }
 // The frames since the last report.
 void close(){LARGE_INTEGER now;QueryPerformanceCounter(&now);close(now);}
 void report(FILE* fp) const {
  std::fprintf(fp,"speed fps=%.1f frames=%llu worst=%.1fms over50ms=%u rays=%.0f%% dlss=%.0f%%\n",fps_,shownFrames_,shownWorst_,shownSlow_,100*rayShare_,100*dlssShare_);
  std::fprintf(fp,"shaders vertex=%u known=%u unknown in the scene=",shaders_.load(),known_.load());
  for(const auto& s:strange_)if(const uint64_t v=s.load())std::fprintf(fp,"%08x/%08x ",unsigned(v>>32),unsigned(v));
  std::fputc('\n',fp);
 }
};
}
