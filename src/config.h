#pragma once
// Game\Bin\GardenRT\garden-rt.ini. Everything but Mode may be edited while
// the game runs, the file is looked at once a second.
#include "log.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace gardenrt {
enum class Mode { DLAA=1, Quality=2, Balanced=3 };
struct Config {
 Mode mode=Mode::DLAA;
 bool rays=true;
 float occlusion=.5f,reflections=.58f,indirect=.72f,sun=.68f;
 float lamps=.75f,neon=1.f,fire=1.f,windows=1.f;
 unsigned view=0; // picture of one part of the frame instead of the game
 bool operator==(const Config&) const = default;
 // Textures of a smaller scene need sharper mip levels.
 float lodBias() const {return mode==Mode::Quality?-.625f:mode==Mode::Balanced?-.875f:0.f;}
 const char* modeName() const {return mode==Mode::Quality?"Quality":mode==Mode::Balanced?"Balanced":"DLAA";}
};
struct ConfigFile {
 std::wstring path;
 FILETIME stamp{};
 bool changed(){
  WIN32_FILE_ATTRIBUTE_DATA a{};
  if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&a)||!CompareFileTime(&a.ftLastWriteTime,&stamp))return false;
  stamp=a.ftLastWriteTime;
  return true;
 }
 std::string text(const wchar_t* key) const {
  wchar_t wide[64]{};
  GetPrivateProfileStringW(L"GardenRT",key,L"",wide,64,path.c_str());
  std::string s;
  for(const wchar_t* p=wide;*p&&*p!=L';'&&*p!=L' '&&*p!=L'\t';++p)s.push_back(*p<128?char(*p):'?');
  return s;
 }
 void number(const wchar_t* key,float lo,float hi,float& out) const {
  const auto s=text(key);
  if(s.empty())return;
  char* end=nullptr;
  const float v=std::strtof(s.c_str(),&end);
  if(*end||!std::isfinite(v)||v<lo||v>hi)
   gardenlog::event("config: %ls=%s ignored, use a number from %g to %g",key,s.c_str(),lo,hi);
  else out=v;
 }
 Config read() const {
  Config c;
  if(GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES){
   gardenlog::event("config: garden-rt.ini is missing, using the defaults and DLAA");
   return c;
  }
  const auto mode=text(L"Mode");
  if(!_stricmp(mode.c_str(),"Quality"))c.mode=Mode::Quality;
  else if(!_stricmp(mode.c_str(),"Balanced"))c.mode=Mode::Balanced;
  else if(!mode.empty()&&_stricmp(mode.c_str(),"DLAA"))gardenlog::event("config: unknown Mode=%s, using DLAA",mode.c_str());
  float rays=1,view=0;
  number(L"RayTracing",0,1,rays);c.rays=rays!=0;
  number(L"AmbientOcclusion",0,1,c.occlusion);
  number(L"Reflections",0,1,c.reflections);
  number(L"IndirectLight",0,1,c.indirect);
  number(L"SunShadows",0,1,c.sun);
  number(L"LampLight",0,1,c.lamps);
  number(L"NeonLight",0,2,c.neon);
  number(L"FireLight",0,2,c.fire);
  number(L"WindowShadows",0,1,c.windows);
  number(L"DebugView",0,13,view);c.view=unsigned(view);
  return c;
 }
};
static void logConfig(const Config& c){
 gardenlog::event("config: Mode=%s RayTracing=%d AmbientOcclusion=%g Reflections=%g IndirectLight=%g SunShadows=%g LampLight=%g NeonLight=%g FireLight=%g WindowShadows=%g DebugView=%u",
  c.modeName(),c.rays,c.occlusion,c.reflections,c.indirect,c.sun,c.lamps,c.neon,c.fire,c.windows,c.view);
}
}
