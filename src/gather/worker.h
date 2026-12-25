#pragma once
// One background thread for CPU-only sampler work. A task owns plain memory:
// no device context, mapped pointer, COM reference or stream-output slot.
#include <atomic>
#include <memory>
#include <type_traits>
#include <windows.h>

namespace gather::detail {
struct CpuTask {
 enum State : unsigned { Idle,Queued,Running,Done };
 std::atomic<unsigned> state{Idle};
 virtual ~CpuTask()=default;
 virtual void run()noexcept=0;
 // Whoever claims a queued task runs it, the worker or its owner.
 bool claim()noexcept{unsigned expected=Queued;return state.compare_exchange_strong(expected,Running,std::memory_order_acq_rel);}
 void execute()noexcept{run();state.store(Done,std::memory_order_release);}
 bool done()const noexcept{return state.load(std::memory_order_acquire)==Done;}
};
class CpuWorker {
 struct Shared {
  SRWLOCK lock=SRWLOCK_INIT;
  HANDLE wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
  std::atomic<bool> stop{false};
  bool retired=false; // protected by lock
  std::shared_ptr<CpuTask> pending;
  ~Shared(){if(wake)CloseHandle(wake);}
 };
 struct Start {std::shared_ptr<Shared> shared;HMODULE module;};
 std::shared_ptr<Shared> shared_;
 HANDLE thread_=nullptr;
 static void work(Shared& sh)noexcept{
  for(;;){
   // An idle thread leaves by itself, so that a hot unload is not blocked
   // by its module reference. It retires only while holding the lock.
   const DWORD why=WaitForSingleObject(sh.wake,8000);
   if(sh.stop.load(std::memory_order_acquire))return;
   std::shared_ptr<CpuTask> task;
   AcquireSRWLockExclusive(&sh.lock);
   if(!sh.pending&&why!=WAIT_OBJECT_0){sh.retired=true;ReleaseSRWLockExclusive(&sh.lock);return;}
   task.swap(sh.pending);
   ReleaseSRWLockExclusive(&sh.lock);
   if(task&&task->claim()){
    task->execute();
   }
  }
 }
 static DWORD WINAPI entry(void* arg)noexcept{
  HMODULE pin{};
  {
   std::unique_ptr<Start> start(static_cast<Start*>(arg));
   pin=start->module;
   work(*start->shared);
  }
  if(pin)FreeLibraryAndExitThread(pin,0);
  return 0;
 }
 bool launch(){
  auto s=std::make_shared<Shared>();
  if(!s->wake)return false;
  auto init=std::make_unique<Start>();
  init->shared=s;
  static const wchar_t anchor=L'Y';
  HMODULE module{};
  if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         &anchor,&module))return false;
  if(module!=GetModuleHandleW(nullptr)&&
     !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,&anchor,&init->module))return false;
  Start* ctx=init.release();
  thread_=CreateThread(nullptr,0,entry,ctx,0,nullptr);
  if(!thread_){
   if(ctx->module)FreeLibrary(ctx->module);
   delete ctx;return false;
  }
  shared_=std::move(s);
  return true;
 }
public:
 CpuWorker()=default;
 CpuWorker(const CpuWorker&)=delete;
 CpuWorker& operator=(const CpuWorker&)=delete;
 ~CpuWorker()noexcept{close(false);}
 // False means that the caller has to run the task itself.
 bool submit(const std::shared_ptr<CpuTask>& task)noexcept try{
  for(unsigned attempt=0;attempt<2;++attempt){
   if(!shared_&&!launch())return false;
   auto old=task;
   bool taken=false;
   // The worker holds this lock only to exchange one pointer.
   for(unsigned i=0;i<64&&!(taken=TryAcquireSRWLockExclusive(&shared_->lock)!=0);++i)YieldProcessor();
   if(!taken)return false;
   if(shared_->retired){
    ReleaseSRWLockExclusive(&shared_->lock);
    CloseHandle(thread_);thread_=nullptr;shared_.reset();
    continue;
   }
   task->state.store(CpuTask::Queued,std::memory_order_release);
   old.swap(shared_->pending);
   ReleaseSRWLockExclusive(&shared_->lock);
   SetEvent(shared_->wake);
   return true;
  }
  return false;
 }catch(...){return false;}
 // The thread never takes a renderer lock and finishes in milliseconds.
 bool close(bool wait)noexcept{
  if(!shared_)return true;
  shared_->stop.store(true,std::memory_order_release);
  SetEvent(shared_->wake);
  const bool left=!wait||WaitForSingleObject(thread_,200)==WAIT_OBJECT_0;
  CloseHandle(thread_);thread_=nullptr;shared_.reset();
  return left;
 }
};
} // namespace gather::detail
