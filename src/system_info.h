#pragma once
// What a problem report needs to know about the PC. No user name, no paths.
#include "log.h"
#include "version.h"
#include <d3d11.h>
#include <dxgi1_4.h>
#include <intrin.h>
#include <psapi.h>
#include <wrl/client.h>

namespace gardeninfo {
using Microsoft::WRL::ComPtr;
static std::string fileVersion(const wchar_t* path){
 DWORD zero=0;const DWORD n=GetFileVersionInfoSizeW(path,&zero);
 if(!n)return "unknown";
 std::string data(n,0);VS_FIXEDFILEINFO* v=nullptr;UINT size=0;
 if(!GetFileVersionInfoW(path,0,n,data.data())||!VerQueryValueW(data.data(),L"\\",reinterpret_cast<void**>(&v),&size)||!v)return "unknown";
 char s[64];
 std::snprintf(s,sizeof(s),"%u.%u.%u.%u",HIWORD(v->dwFileVersionMS),LOWORD(v->dwFileVersionMS),HIWORD(v->dwFileVersionLS),LOWORD(v->dwFileVersionLS));
 return s;
}
static std::string moduleVersion(HMODULE m){ // null is the game itself
 wchar_t path[2048]{};
 return GetModuleFileNameW(m,path,2048)?fileVersion(path):"unknown";
}
static DWORD registry(const wchar_t* key){
 DWORD v=0,n=sizeof(v);
 RegGetValueW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",key,RRF_RT_REG_DWORD,nullptr,&v,&n);
 return v;
}
static void windows(){
 OSVERSIONINFOW os{sizeof(os)};
 using Get=LONG(WINAPI*)(OSVERSIONINFOW*);
 if(auto get=reinterpret_cast<Get>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"),"RtlGetVersion")))get(&os);
 int regs[4]{};char cpu[49]{};
 __cpuid(regs,0x80000000);
 if(unsigned(regs[0])>=0x80000004u)for(int i=0;i<3;++i){__cpuid(regs,0x80000002+i);std::memcpy(cpu+16*i,regs,16);}
 for(size_t n=std::strlen(cpu);n&&cpu[n-1]==' ';)cpu[--n]=0;
 MEMORYSTATUSEX ram{sizeof(ram)};GlobalMemoryStatusEx(&ram);
 gardenlog::event("system: Windows %lu.%lu.%lu.%lu, %s, RAM %llu MB, free %llu MB",os.dwMajorVersion,os.dwMinorVersion,
  os.dwBuildNumber,registry(L"UBR"),cpu,ram.ullTotalPhys>>20,ram.ullAvailPhys>>20);
}
static void graphics(ID3D11Device* d){
 ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> a;DXGI_ADAPTER_DESC desc{};
 if(!d||FAILED(d->QueryInterface(IID_PPV_ARGS(&dxgi)))||FAILED(dxgi->GetAdapter(&a))||FAILED(a->GetDesc(&desc))){
  gardenlog::event("system: graphics card unknown");return;
 }
 LARGE_INTEGER v{};a->CheckInterfaceSupport(__uuidof(IDXGIDevice),&v);
 gardenlog::event("system: %ls (%04x:%04x), %llu MB, driver %u.%u.%u.%u, feature level %x",desc.Description,desc.VendorId,desc.DeviceId,
  static_cast<unsigned long long>(desc.DedicatedVideoMemory>>20),HIWORD(v.HighPart),LOWORD(v.HighPart),HIWORD(v.LowPart),LOWORD(v.LowPart),
  unsigned(d->GetFeatureLevel()));
 if(desc.VendorId!=0x10de)gardenlog::event("problem: this is not an NVIDIA card, ray tracing and DLSS cannot start");
}
static void memory(ID3D11Device* d,FILE* fp){
 ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> a;ComPtr<IDXGIAdapter3> a3;DXGI_QUERY_VIDEO_MEMORY_INFO video{};
 if(d&&SUCCEEDED(d->QueryInterface(IID_PPV_ARGS(&dxgi)))&&SUCCEEDED(dxgi->GetAdapter(&a))&&SUCCEEDED(a.As(&a3)))
  a3->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&video);
 PROCESS_MEMORY_COUNTERS_EX p{};p.cb=sizeof(p);
 GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&p),sizeof(p));
 std::fprintf(fp,"memory video=%lluMB of %lluMB game=%lluMB\n",static_cast<unsigned long long>(video.CurrentUsage>>20),
  static_cast<unsigned long long>(video.Budget>>20),static_cast<unsigned long long>(p.PrivateUsage>>20));
}
// Overlays and other mods live in the game process too. Names only, and
// nothing that Windows itself brings.
static void modules(){
 HMODULE list[1024];DWORD bytes=0;
 if(!EnumProcessModules(GetCurrentProcess(),list,sizeof(list),&bytes))return;
 wchar_t system[MAX_PATH]{};
 const size_t root=GetWindowsDirectoryW(system,MAX_PATH);
 std::string names;
 for(DWORD i=0;i<(std::min<DWORD>)(1024,bytes/sizeof(HMODULE));++i){
  wchar_t path[2048]{};
  if(!GetModuleFileNameW(list[i],path,2048)||!_wcsnicmp(path,system,root))continue;
  const wchar_t* base=std::wcsrchr(path,L'\\');
  for(const wchar_t* p=base?base+1:path;*p;++p)names.push_back(*p<128?char(*p):'?');
  names.push_back(' ');
 }
 gardenlog::event("modules: %s",names.c_str());
}
static void header(ID3D11Device* d,HMODULE reshade,const std::wstring& dlss){
 const auto game=moduleVersion(nullptr);
 gardenlog::event("Garden RT %s, made for game %s",GARDEN_VERSION,GARDEN_GAME_BUILD);
 gardenlog::event("game %s, ReShade %s, nvngx_dlss.dll %s",game.c_str(),moduleVersion(reshade).c_str(),fileVersion(dlss.c_str()).c_str());
 if(game!=GARDEN_GAME_BUILD)gardenlog::event("problem: another game version, its shaders may be unknown to the mod");
 windows();graphics(d);
}
}
