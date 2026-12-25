// Entry point: ReShade events of the game's D3D11 device.
#include <windows.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <reshade.hpp>
#include <wrl/client.h>
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>
using namespace reshade::api;
using Microsoft::WRL::ComPtr;
#include "frame/guide.h"
#include "garden_rt.h"

namespace {
effect_runtime* rt=nullptr;
std::atomic<uint64_t> frame=0;
HMODULE reshadeModule=nullptr;

unsigned fnv(const void* code,size_t size){
 unsigned h=2166136261u;
 for(size_t i=0;i<size;++i)h=(h^static_cast<const unsigned char*>(code)[i])*16777619u;
 return h;
}
// Every shader of the game is known by the hash of its bytecode.
void init(device* dev,pipeline_layout,uint32_t count,const pipeline_subobject* so,pipeline p){
 if(dev->get_api()!=device_api::d3d11)return;
 for(unsigned i=0;i<count;i++){
  const auto type=so[i].type;
  const bool cs=type==pipeline_subobject_type::compute_shader,vs=type==pipeline_subobject_type::vertex_shader;
  if(!cs&&!vs&&type!=pipeline_subobject_type::pixel_shader)continue;
  auto d=static_cast<const shader_desc*>(so[i].data);
  if(!d||!d->code||d->code_size<20||d->code_size>2000000)continue;
  const unsigned hash=fnv(d->code,d->code_size);
  if(cs){ts4screen::initCS(p.handle,hash);continue;}
  if(!vs)guide::materials.init(p.handle,hash,d->code,d->code_size);
  gardenrt::init(p.handle,vs,hash,d->code,d->code_size);
  std::lock_guard lock(guide::mx);
  guide::hashes[p.handle]=hash;
 }
}
void destroy(device* dev,pipeline p){
 if(dev->get_api()!=device_api::d3d11)return;
 gardenrt::erase(p.handle);
 guide::materials.erase(p.handle);
 std::lock_guard lock(guide::mx);
 guide::hashes.erase(p.handle);
}
bool foreign(command_list* c){return guide::inside||!guide::supported(c->get_device());}
void bind(command_list* cmd,pipeline_stage st,pipeline p){
 if(foreign(cmd))return;
 if((st&pipeline_stage::pixel_shader)!=0)guide::shader(cmd,p.handle);
 if((st&pipeline_stage::vertex_shader)!=0)guide::shader(cmd,p.handle,true);
}
void targets(command_list* cmd,uint32_t count,const resource_view* views,resource_view depth){
 if(foreign(cmd))return;
 if(gardenrt::running)gardenrt::jitter.targets(cmd,count,views,depth);
 gardenrt::mapTargets(cmd,count,views,depth);
 guide::mark(cmd,count,views,depth);
}
void descriptors(command_list* cmd,shader_stage st,pipeline_layout,uint32_t,const descriptor_table_update& u){
 if(!foreign(cmd))guide::bindcb(cmd,st,u);
}
void exec(command_list* c,command_list* sc){
 if(!guide::run||foreign(c))return;
 gardenrt::submit(c,sc,frame.load());
 guide::submit(c,sc,frame.load());
}
void endlist(command_list* c){
 if(foreign(c))return;
 gardenrt::mapClose(c);
 guide::ondraw(c,frame.load(),0,true);
}
void releaseDevice(device* d){
 if(d->get_api()!=device_api::d3d11||guide::run)return;
 gardenrt::jitter.clear();gardenrt::waterMap.clear();gardenrt::poolBelow.clear();
 guide::materials.clear();
}
bool compute(command_list* c,uint32_t x,uint32_t y,uint32_t z){
 return gardenrt::running&&c&&!foreign(c)&&ts4screen::dispatch(c,x,y,z);
}
bool copyScene(command_list* c,resource src,uint32_t sub,const subresource_box* box,resource dst,uint32_t dstSub,const subresource_box* dstBox,filter_mode){
 if(guide::inside||!gardenrt::running||!rt||sub||dstSub||c!=guide::immediate||
    dst.handle!=rt->get_current_back_buffer().handle)return false;
 const auto f=frame.load();
 if(ts4screen::beforeCopy(c,f,src.handle,box,dstBox,gardenrt::reconstruct)){
  auto& t=gardenrt::t;
  ++t.accepted;t.previous=f;++t.run;
 }
 return false;
}
void resetcmd(command_list* c){
 if(guide::inside||c->get_device()->get_api()!=device_api::d3d11)return;
 gardenrt::reset(c);
 guide::reset(c);
}
bool geometry(command_list* c,uint32_t n,uint32_t i,uint32_t first,int32_t base,uint32_t inst,bool indexed){
 if(!guide::run||foreign(c))return false;
 const auto f=frame.load();
 guide::DrawInfo state;
 guide::ondraw(c,f,indexed?0:n,false,&state);
 gardenrt::observe(c,f,n,i,first,base,inst,indexed,state);
 if(gardenrt::redraw(c,n,i,first,base,inst,indexed,state))return true;
 if(!indexed||!state.main)return false;
 gardenrt::Internal scope;
 return guide::materials.apply(reinterpret_cast<ID3D11DeviceContext*>(c->get_native()),state.id,state.vs,state.ps,n,i,first,base,inst);
}
bool draw(command_list* c,uint32_t n,uint32_t i,uint32_t first,uint32_t inst){return geometry(c,n,i,first,0,inst,false);}
bool indexed(command_list* c,uint32_t n,uint32_t i,uint32_t first,int32_t base,uint32_t inst){return geometry(c,n,i,first,base,inst,true);}
// A game folder that cannot be written to must not end in silence.
bool openLog(const std::wstring& dir){
 if(gardenlog::open(dir))return true;
 const DWORD why=GetLastError();
 wchar_t base[2048]{};
 const DWORD n=GetEnvironmentVariableW(L"LOCALAPPDATA",base,2048);
 const auto other=std::wstring(base)+L"\\GardenRT-logs";
 const bool saved=n&&n<2048&&(CreateDirectoryW(other.c_str(),nullptr),gardenlog::open(other+L"\\"));
 char line[200];
 std::snprintf(line,sizeof(line),"Garden RT cannot write to Game\\Bin\\GardenRT\\logs (error %lu), %s",why,
  saved?"its log is in %LocalAppData%\\GardenRT-logs":"there is no log");
 reshade::log::message(reshade::log::level::warning,line);
 if(saved)gardenlog::event("problem: no permission to write to Game\\Bin\\GardenRT\\logs (error %lu)",why);
 return saved;
}
void start(effect_runtime* r){
 if(rt)return;
 const auto dir=gardenrt::folder();
 CreateDirectoryW(dir.c_str(),nullptr);CreateDirectoryW((dir+L"logs").c_str(),nullptr);
 const bool first=!gardenlog::file&&openLog(dir+L"logs\\");
 const bool dx11=r->get_device()->get_api()==device_api::d3d11;
 auto* native=dx11?reinterpret_cast<ID3D11Device*>(r->get_device()->get_native()):nullptr;
 if(first)gardeninfo::header(native,reshadeModule,dir+L"nvngx_dlss.dll");
 if(!dx11){
  gardenlog::event("problem: the game does not run in DirectX 11 (api %x), the mod stays off",unsigned(r->get_device()->get_api()));
  return;
 }
 frame=0;rt=r;
 guide::start(r);
 gardenrt::start(dir,native);
}
void stop(effect_runtime* r){
 if(rt!=r)return;
 // Turn new callbacks away from both layers before either starts to clean up.
 guide::run=false;
 gardenrt::stop();
 guide::stop();
 rt=nullptr;
}
void present(command_queue*,swapchain* sc,const rect*,const rect*,uint32_t,const rect*){
 if(!rt||sc->get_device()!=rt->get_device()||sc->get_current_back_buffer().handle!=rt->get_current_back_buffer().handle)return;
 gardenrt::present(frame.load());
 guide::render(rt,frame.load());
 frame++;
}
}

// When the process ends, other libraries have already let go of their devices.
// Destroying ours then would release them twice, Windows takes everything back.
extern "C" BOOL WINAPI _DllMainCRTStartup(HINSTANCE,DWORD,LPVOID);
extern "C" BOOL WINAPI GardenEntry(HINSTANCE m,DWORD reason,LPVOID ending){
 if(reason==DLL_PROCESS_DETACH&&ending){reshade::unregister_addon(m);return TRUE;}
 return _DllMainCRTStartup(m,reason,ending);
}

BOOL APIENTRY DllMain(HMODULE m,DWORD reason,LPVOID){
 if(reason==DLL_PROCESS_ATTACH){
  if(!reshade::register_addon(m))return FALSE;
  reshadeModule=reshade::internal::get_reshade_module_handle();
  using reshade::register_event;using E=reshade::addon_event;
  register_event<E::create_sampler>(TS4Material::sampler);
  register_event<E::init_sampler>(TS4Material::sampled);
  register_event<E::init_pipeline>(init);register_event<E::destroy_pipeline>(destroy);
  register_event<E::map_buffer_region>(guide::onmap);
  register_event<E::unmap_buffer_region>(guide::onunmap);
  register_event<E::update_buffer_region>(guide::update);
  register_event<E::update_buffer_region_command>(guide::updateCmd);
  register_event<E::reset_command_list>(resetcmd);
  register_event<E::destroy_command_list>(resetcmd);
  register_event<E::dispatch>(compute);
  register_event<E::copy_texture_region>(copyScene);
  register_event<E::clear_render_target_view>(gardenrt::mapClearColor);
  register_event<E::clear_depth_stencil_view>(gardenrt::mapClearDepth);
  register_event<E::destroy_device>(releaseDevice);
  register_event<E::close_command_list>(endlist);
  register_event<E::execute_secondary_command_list>(exec);
  register_event<E::bind_pipeline>(bind);
  register_event<E::bind_render_targets_and_depth_stencil>(targets);
  register_event<E::push_descriptors>(descriptors);
  register_event<E::draw>(draw);register_event<E::draw_indexed>(indexed);
  register_event<E::init_effect_runtime>(start);register_event<E::destroy_effect_runtime>(stop);
  register_event<E::present>(present);
 }else if(reason==DLL_PROCESS_DETACH)reshade::unregister_addon(m);
 return TRUE;
}
