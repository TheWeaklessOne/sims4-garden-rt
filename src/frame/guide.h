#pragma once
#include "camera.h"
#include "depth.h"
#include "garden.h"
#include "garden_material.h"
#include "composite.h"
#include <array>
#include <algorithm>
#include <cstring>
// The rendering thread may execute previously recorded contexts. Snapshot on the
// recording context, then consume once on the swap chain's immediate context.
namespace guide {
using namespace reshade::api;
using Microsoft::WRL::ComPtr;
using Camera=std::array<float,72>;
static std::mutex mx;
// Changes at every stop under mx. A recorder which started before a resize
// must not publish into the next session, even at the same resolution.
static std::atomic<uint64_t> session=0;
static thread_local bool inside=false;
static thread_local struct { void* ptr; uint64_t id; uint64_t session; } mapped{};
static std::atomic<unsigned> width=0,height=0;
static unsigned depthW=0,depthH=0,depthSamples=0;
static unsigned hits=0,copies=0; // frames with the picture of the scene, copies of it
static uint64_t snapFrame=0,fallbackFrame=0,heldFrame=0;
static ComPtr<ID3D11Texture2D> held;
static std::map<uint64_t,Camera> cameras;
struct Ballot { unsigned count=0; Camera cam{}; ComPtr<ID3D11DepthStencilView> z; uint64_t cb2=0; };
using Votes=std::map<std::pair<uint64_t,uint64_t>,Ballot>;
static Votes votes;
static std::map<command_list*,Votes> recorded;
static std::map<uint64_t,uint64_t> versions;
static uint64_t serial=0;
static ComPtr<ID3D11DepthStencilView> depth;
static ComPtr<ID3D11Texture2D> original,processed;
static ComPtr<ID3D11RenderTargetView> processedView;
static ComPtr<ID3DDeviceContextState> state;
static TS4Depth resolver;
static TS4Garden garden; // contact shadows and bounced colour from the finished picture
static TS4Material materials;
static TS4Compositor compositor;
static std::atomic<bool> run=false;
static std::atomic<device*> gameDevice=nullptr;
static bool supported(device* d){
 return d && d==gameDevice.load(std::memory_order_acquire) && d->get_api()==device_api::d3d11;
}
// The pixel shader of the first interface draw. The scene is complete before it.
static constexpr unsigned interfacePS=0xb253ed43u;
struct Current {
 uint64_t vsId=0;
 unsigned ps=0,vs=0;
 ComPtr<ID3D11RenderTargetView> lastScene;
 uint64_t cb2=0;
 bool scene=false;
 ComPtr<ID3D11DepthStencilView> z;
 bool armed=false;
 ComPtr<ID3D11RenderTargetView> current;
 // Do not keep swap chain references after the API callback.
};
static std::map<command_list*,Current> ctxs;
static std::map<uint64_t,unsigned> hashes; // of all vertex and pixel shaders
static void capture(const void* ptr,uint64_t id,uint64_t epoch) {
 if(!ptr)return;
 Camera a;
 memcpy(a.data(),ptr,sizeof(a));
 bool good=ts4_valid(a.data());
 std::lock_guard l(mx);
 if(!run||epoch!=session)return;
 if(good){cameras[id]=a;versions[id]=++serial;}
 else cameras.erase(id);
}
static void onmap(device* d,resource b,uint64_t off,uint64_t size,map_access access,void **data) {
 const auto current=session.load();
 if(!run||inside||!data||!*data||!b.handle||off!=0||size<288||access==map_access::read_only||!supported(d))return;
 auto len=d->get_resource_desc(b).buffer.size;
 if(len==288)mapped={*data,b.handle,current};
}
static void onunmap(device* d,resource b) {
 // stop() can clear only its own thread's records. Drop a finished mapping
 // even while no runtime exists, its address is invalid after this call.
 auto cam=mapped;
 if(cam.ptr&&b.handle==cam.id)mapped={};else cam={};
 if(!run||!supported(d))return;
 if(cam.ptr)capture(cam.ptr,cam.id,cam.session);
}
static bool update(device* d,const void* ptr,resource b,uint64_t off,uint64_t size) {
 const auto current=session.load();
 if(run&&!inside&&ptr&&b.handle&&off==0&&size>=288&&supported(d)){
  auto len=d->get_resource_desc(b).buffer.size;
  if(len==288)capture(ptr,b.handle,current);
 }
 return false;
}
static bool updateCmd(command_list* c,const void* ptr,resource b,uint64_t off,uint64_t size){
 return update(c->get_device(),ptr,b,off,size);
}
static void bindcb(command_list* c,shader_stage st,const descriptor_table_update&u) {
 if(!run||inside||u.type!=descriptor_type::constant_buffer||(st&shader_stage::vertex)==0||u.binding>2)return;
 if(u.binding+u.count<=2)return;
 std::lock_guard l(mx);
 if(!run)return;
 ctxs[c].cb2=static_cast<const buffer_range*>(u.descriptors)[2-u.binding].buffer.handle;
}
static std::map<command_list*,unsigned> captured;
static command_list* immediate=nullptr;
static void reset(command_list*c){
 // Retire views only after dropping the registry lock. Destroy callbacks
 // can themselves run under a driver lock on another thread.
 decltype(ctxs)::node_type oldContext;
 decltype(recorded)::node_type oldVotes;
 std::lock_guard l(mx);
 oldContext=ctxs.extract(c);captured.erase(c);
 oldVotes=recorded.extract(c);
}
static void submit(command_list*c,command_list*secondary,uint64_t frame){
 if(!run||inside)return;
 const auto current=session.load();
 ComPtr<ID3D11Texture2D> source,backup;
 ComPtr<ID3D11RenderTargetView> oldScene;
 Votes oldVotes;
 std::unique_lock l(mx);
 if(!run||current!=session)return;
 if(c==immediate){
  const auto shot=captured[secondary];
  if(shot==2)fallbackFrame=frame;
  if(shot==1){
   // ExecuteCommandList has not executed yet. Preserve the first UI boundary
   // if a subsequent list will overwrite it with an already composited HUD.
   if(snapFrame==frame&&heldFrame!=frame&&frame&&original){
    source=original;backup=held;
   }
   snapFrame=frame;
  }
  auto it=recorded.find(secondary);
  if(it!=recorded.end())for(const auto &[k,v]:it->second){
   auto &b=votes[k];
   if(!b.count)b=v;
   else b.count+=v.count;
  }
 }else{
  // Recording and GPU submission often straddle different Present calls.
  captured[c]=captured[secondary];
  oldVotes.swap(recorded[c]);
  recorded[c].swap(recorded[secondary]);
  captured[secondary]=false;
  oldScene.Swap(ctxs[secondary].lastScene);
 }
 l.unlock();
 // The immediate context orders this copy before ExecuteCommandList.
 // No worker needs to wait for its D3D11 calls to update a ballot.
 if(source){
  auto ctx=(ID3D11DeviceContext*)c->get_native();
  if(!backup){
   D3D11_TEXTURE2D_DESC desc{};source->GetDesc(&desc);
   ComPtr<ID3D11Device> d;ctx->GetDevice(&d);
   if(FAILED(d->CreateTexture2D(&desc,nullptr,&backup)))return;
  }
  ctx->CopyResource(backup.Get(),source.Get());
  std::lock_guard publish(mx);
  if(run&&current==session&&source.Get()==original.Get()&&snapFrame==frame){
   if(!held)held.Swap(backup);
   heldFrame=frame;
  }
 }
}
static bool sceneSize(unsigned w,unsigned h) {
 const uint64_t outW=width.load(),outH=height.load();
 // Integer internal sizes may differ by up to a single rounded pixel on each axis.
 return outW && outH && w*100ull>=outW*45 && h*100ull>=outH*45 &&
        w<=outW && h<=outH && std::abs(double(w*outH)-double(h*outW))<=double(outW+outH);
}
static void mark(command_list* c,unsigned count,const resource_view* views,resource_view dsv){
 if(!run||inside)return;
 const auto current=session.load();
 // Inspect the views while the caller owns them. Pointer swaps retain the
 // previous references until after mx is released, even on a null binding.
 ComPtr<ID3D11RenderTargetView> color;
 ComPtr<ID3D11DepthStencilView> z,candidate;
 unsigned w=0,h=0,samples=0;
 if(count&&views[0].handle){
  auto id=c->get_device()->get_resource_from_view(views[0]);
  if(id.handle){
   auto td=c->get_device()->get_resource_desc(id).texture;
   if(sceneSize(td.width,td.height)&&td.samples>=1)
    color=reinterpret_cast<ID3D11RenderTargetView*>(views[0].handle);
  }
 }
 if(count&&dsv.handle){
  auto id=c->get_device()->get_resource_from_view(dsv);
  if(id.handle){
   auto td=c->get_device()->get_resource_desc(id).texture;
   if(sceneSize(td.width,td.height)){
    w=td.width;h=td.height;samples=td.samples;
    z=reinterpret_cast<ID3D11DepthStencilView*>(dsv.handle);
    candidate=z;
   }
  }
 }
 std::lock_guard l(mx);
 if(!run||current!=session)return;
 auto &s=ctxs[c];
 s.armed=!!color;s.scene=!!z;
 color.Swap(s.current);
 z.Swap(s.z);
 if(candidate&&(!depth||samples>depthSamples||w>depthW)){
  depth.Swap(candidate);
  depthW=w;depthH=h;depthSamples=samples;
 }
}
static void shader(command_list*c,uint64_t p,bool vs=false) {
 if(!run||inside)return;
 std::lock_guard l(mx);
 if(!run)return;
 auto it=hashes.find(p);auto& s=ctxs[c];
 if(vs)s.vsId=p;
 (vs?s.vs:s.ps)=it==hashes.end()?0:it->second;
}

struct DrawInfo{uint64_t id{};unsigned vs{},ps{};bool scene{},main{};};
static void ondraw(command_list*c,uint64_t frame,unsigned count=0,bool atEnd=false,DrawInfo* info=nullptr) {
 if(!run||inside)return;
 const auto current=session.load();
 ComPtr<ID3D11RenderTargetView> view,retired;
 ComPtr<ID3D11Texture2D> dest;
 std::unique_lock l(mx);
 if(!run||current!=session)return;
 auto &s=ctxs[c];
 if(!atEnd){
 if(info)*info={s.vsId,s.vs,s.ps,s.scene,s.scene&&s.armed&&s.z};
 retired.Swap(s.lastScene);
 if(count==4&&s.ps==0x0e990462&&s.vs==0xf26b682e&&s.armed&&!s.z)s.lastScene=s.current;
 if(s.scene&&s.z&&s.cb2){
  auto it=cameras.find(s.cb2);
  if(it!=cameras.end()){
   auto &b=(c==immediate?votes:recorded[c])[{(uint64_t)s.z.Get(),versions[s.cb2]}];
   if(!b.count++){b.z=s.z;b.cam=it->second;b.cb2=s.cb2;}
  }
 }
 if(!s.armed||s.ps!=interfacePS||!frame)return;
 }
 if((c==immediate?snapFrame==frame:captured[c]))return;
 view=atEnd?s.lastScene:s.current;
 if(!view)return;
 if(original&&processed&&processedView)dest=atEnd?processed:original;
 // The command list itself is serialized by D3D11. Workers on unrelated
 // contexts can proceed while this callback queries or copies resources.
 l.unlock();
 ComPtr<ID3D11Resource> res;view->GetResource(&res);
 ComPtr<ID3D11Texture2D> t;if(FAILED(res.As(&t)))return;
 D3D11_TEXTURE2D_DESC desc{};t->GetDesc(&desc);
 if(desc.Width!=width||desc.Height!=height||!desc.SampleDesc.Count || desc.ArraySize!=1||desc.MipLevels!=1)return;
 const bool msaa=desc.SampleDesc.Count>1;
 if(desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM&&desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM&&desc.Format!=DXGI_FORMAT_R8G8B8A8_TYPELESS&&desc.Format!=DXGI_FORMAT_B8G8R8A8_TYPELESS)return;
 if(!dest){
  auto dev=(ID3D11Device*)c->get_device()->get_native();
  desc.SampleDesc={1,0};
  desc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
  desc.Usage=D3D11_USAGE_DEFAULT;desc.CPUAccessFlags=0;desc.MiscFlags=0;
  if(desc.Format==DXGI_FORMAT_R8G8B8A8_TYPELESS)desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
  if(desc.Format==DXGI_FORMAT_B8G8R8A8_TYPELESS)desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
  ComPtr<ID3D11Texture2D> a,b;
  ComPtr<ID3D11RenderTargetView> target;
  if(FAILED(dev->CreateTexture2D(&desc,nullptr,&a))||
     FAILED(dev->CreateTexture2D(&desc,nullptr,&b))||
     FAILED(dev->CreateRenderTargetView(b.Get(),nullptr,&target)))return;
  // Publish only a complete allocation. A competing recorder may have
  // won in the meantime, so use the same winner on every deferred list.
  std::lock_guard publish(mx);
  if(!run||current!=session||width!=desc.Width||height!=desc.Height)return;
  if(!original||!processed||!processedView){
   original.Swap(a);processed.Swap(b);processedView.Swap(target);
  }
  dest=atEnd?processed:original;
 }
 auto ctx=(ID3D11DeviceContext*)c->get_native();
 if(msaa){
  D3D11_TEXTURE2D_DESC dst{};dest->GetDesc(&dst);
  ctx->ResolveSubresource(dest.Get(),0,t.Get(),0,dst.Format);
 }else ctx->CopyResource(dest.Get(),t.Get());
 std::lock_guard publish(mx);
 if(!run||current!=session||dest.Get()!=(atEnd?processed.Get():original.Get()))return;
 if(c==immediate){if(atEnd)fallbackFrame=frame;else snapFrame=frame;}
 else captured[c]=atEnd?2:1;
 ++copies;
}
static void start(effect_runtime* r){
 uint32_t w,h;r->get_screenshot_width_and_height(&w,&h);width=w;height=h;
 immediate=r->get_command_queue()->get_immediate_command_list();
 gameDevice.store(r->get_device(),std::memory_order_release);
 run=true;
}
static void stop(){
 run=false;gameDevice=nullptr;mapped={};
 {
  // Detach everything a recorder can still publish or read in one step. The
  // final references are released after mx, because driver teardown may call
  // back into us or wait for a deferred recorder to finish.
  Votes oldVotes;
  decltype(ctxs) oldContexts;
  decltype(recorded) oldRecorded;
  ComPtr<ID3D11DepthStencilView> oldDepth;
  ComPtr<ID3D11Texture2D> oldOriginal,oldProcessed,oldHeld;
  ComPtr<ID3D11RenderTargetView> oldView;
  std::lock_guard l(mx);
  ++session;
  oldDepth.Swap(depth);oldOriginal.Swap(original);oldProcessed.Swap(processed);oldView.Swap(processedView);oldHeld.Swap(held);
  depthW=depthH=depthSamples=0;
  snapFrame=fallbackFrame=heldFrame=0;
  cameras.clear();votes.swap(oldVotes);ctxs.swap(oldContexts);captured.clear();recorded.swap(oldRecorded);versions.clear();immediate=nullptr;
 }
 // Only the thread of the runtime uses the rest.
 garden.clear();resolver.clear();compositor.clear();state.Reset();
}
// After the interface was drawn: contact shadows on the scene, then the
// interface back on top of it.
static void render(effect_runtime* r,uint64_t frame){
 if(!run||inside)return;
 Camera curr{};unsigned best=0;
 bool copied=false;
 ComPtr<ID3D11DepthStencilView> dsv;
 {
  Votes oldVotes;
  decltype(ctxs)::node_type oldContext;
  ComPtr<ID3D11DepthStencilView> oldDepth;
  std::lock_guard l(mx);
  const Ballot* winner=nullptr;
  for(auto &[key,b]:votes)if(b.count>best){best=b.count;winner=&b;}
  if(winner){curr=winner->cam;dsv=winner->z;}
  copied=frame&&(snapFrame==frame||fallbackFrame==frame)&&original&&processedView;
  // Keep the most recent version of still-bound CBs. A worker may already be
  // recording next frame on a deferred context while this one is presented.
  if(versions.size()>1024){cameras.clear();versions.clear();}
  votes.swap(oldVotes);
  oldContext=ctxs.extract(immediate);
  oldDepth.Swap(depth);depthW=depthH=depthSamples=0;
 }
 if(!copied||!best||!dsv)return;
 auto ctx=reinterpret_cast<ID3D11DeviceContext*>(r->get_command_queue()->get_immediate_command_list()->get_native());
 inside=true;
 if(heldFrame==frame&&held)ctx->CopyResource(original.Get(),held.Get());
 else if(snapFrame!=frame)ctx->CopyResource(original.Get(),processed.Get());
 ComPtr<ID3D11DeviceContext1> newer;
 ComPtr<ID3DDeviceContextState> old;
 if(SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&newer)))&&!state){
  ComPtr<ID3D11Device> d;ctx->GetDevice(&d);
  ComPtr<ID3D11Device1> d1;
  D3D_FEATURE_LEVEL fl=d->GetFeatureLevel();
  if(SUCCEEDED(d.As(&d1)))d1->CreateDeviceContextState(0,&fl,1,D3D11_SDK_VERSION,__uuidof(ID3D11Device),nullptr,&state);
 }
 if(newer&&state){
  newer->SwapDeviceContextState(state.Get(),&old);
  if(auto srv=resolver.resolve(ctx,dsv.Get(),curr[31]>0)){
   ctx->CopyResource(processed.Get(),original.Get());
   ctx->ClearState();
   const bool shaded=garden.apply(ctx,srv,processed.Get(),curr.data());
   ctx->ClearState();
   compositor.sharpen=.18f;
   auto back=reinterpret_cast<ID3D11Texture2D*>(r->get_current_back_buffer().handle);
   if(shaded&&compositor.merge(ctx,original.Get(),processed.Get(),back))++hits;
  }
  ctx->ClearState();newer->SwapDeviceContextState(old.Get(),nullptr);
 }
 inside=false;
}
static void report(FILE* f){fprintf(f,"picture done=%u copies=%u\n",hits,copies);}
}
