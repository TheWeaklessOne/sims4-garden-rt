#pragma once
// One text file per game session in Game\Bin\GardenRT\logs. The newest is
// garden-rt.log, the four sessions before it are garden-rt.1.log to .4.log.
// Every line reaches the disk at once, so the end survives a crash.
#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <share.h>
#include <string>

namespace gardenlog {
inline constexpr int sessions=5;
// Counters stop here, about seven hours. Events may use another megabyte.
inline constexpr long reportLimit=4*1024*1024,limit=5*1024*1024;
static std::atomic<FILE*> file=nullptr; // never closed
static ULONGLONG begin=0;
static std::atomic<unsigned long long> frame=0;

static std::wstring name(const std::wstring& dir,int n){
 return dir+(n?L"garden-rt."+std::to_wstring(n)+L".log":std::wstring(L"garden-rt.log"));
}
// A resize of the game window starts the add-on again in the same file.
static bool open(const std::wstring& dir){
 for(int n=sessions-1;n>0;--n)MoveFileExW(name(dir,n-1).c_str(),name(dir,n).c_str(),MOVEFILE_REPLACE_EXISTING);
 begin=GetTickCount64();
 return (file=_wfsopen(name(dir,0).c_str(),L"w",_SH_DENYWR))!=nullptr;
}
// The lock of the file keeps lines of two threads apart. Nothing here calls Direct3D.
static void event(const char* format,...){
 FILE* f=file;
 if(!f||ftell(f)>limit)return;
 SYSTEMTIME t;GetLocalTime(&t);
 _lock_file(f);
 std::fprintf(f,"%02u:%02u:%02u.%03u f%llu ",t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,frame.load());
 va_list args;va_start(args,format);std::vfprintf(f,format,args);va_end(args);
 std::fputc('\n',f);std::fflush(f);
 _unlock_file(f);
}
// print writes any number of lines of counters. It may call Direct3D and take
// locks of its own, so no lock is held here. An event may fall between its lines.
template<class Print> static void report(const char* why,Print&& print){
 FILE* f=file;
 if(!f||ftell(f)>reportLimit)return;
 SYSTEMTIME t;GetLocalTime(&t);
 std::fprintf(f,"\n%02u:%02u:%02u f%llu == report: %s, minute %.1f\n",t.wHour,t.wMinute,t.wSecond,frame.load(),why,(GetTickCount64()-begin)/60000.);
 print(f);
 std::fputs("== end\n\n",f);std::fflush(f);
}
}
