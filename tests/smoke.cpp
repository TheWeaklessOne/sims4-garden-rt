// Loads the built add-on through ReShade in an empty D3D11 window that is never
// shown, edits garden-rt.ini while it runs, resizes the picture and leaves.
// Exit code 0 when the log says what it should. Ray tracing and DLSS need the
// scene of the game, so this proves loading, settings, logging and exit only.
#include <windows.h>
#include <d3d11.h>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

static std::string read(const char* path){
 std::ifstream f(path,std::ios::binary);
 return {std::istreambuf_iterator<char>(f),{}};
}
static int failed=0;
static void check(bool ok,const char* what){std::printf("  %s  %s\n",ok?"ok  ":"FAIL",what);failed+=!ok;}
static const char* const ini="GardenRT\\garden-rt.ini";
static const char* const logFile="GardenRT\\logs\\garden-rt.log";

int main(){
 WNDCLASSW c{};c.lpfnWndProc=DefWindowProcW;c.hInstance=GetModuleHandleW(nullptr);c.lpszClassName=L"GardenSmoke";RegisterClassW(&c);
 HWND w=CreateWindowW(c.lpszClassName,L"smoke",WS_OVERLAPPEDWINDOW,0,0,1280,720,nullptr,nullptr,c.hInstance,nullptr);
 DXGI_SWAP_CHAIN_DESC d{};
 d.BufferDesc={1280,720,{60,1},DXGI_FORMAT_R8G8B8A8_UNORM};d.SampleDesc.Count=1;
 d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;d.BufferCount=2;d.OutputWindow=w;d.Windowed=TRUE;d.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
 ComPtr<IDXGISwapChain> swap;ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
 if(FAILED(D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,&swap,&dev,nullptr,&ctx)))return 2;
 const auto run=[&](int ms){
  for(const auto end=GetTickCount64()+ms;GetTickCount64()<end;Sleep(4)){
   MSG m;while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE))DispatchMessageW(&m);
   ComPtr<ID3D11Texture2D> t;ComPtr<ID3D11RenderTargetView> v;
   const float blue[4]={0,0,.5f,1};
   if(SUCCEEDED(swap->GetBuffer(0,IID_PPV_ARGS(&t)))&&SUCCEEDED(dev->CreateRenderTargetView(t.Get(),nullptr,&v)))ctx->ClearRenderTargetView(v.Get(),blue);
   v.Reset();t.Reset();
   swap->Present(0,0);
  }
 };
 run(2000);
 check(GetModuleHandleW(L"garden-rt.addon64")!=nullptr,"ReShade loaded the add-on");
 auto text=read(ini);
 const auto put=[&](const char* from,const char* to){const auto at=text.find(from);if(at!=text.npos)text.replace(at,std::string(from).size(),to);};
 put("Reflections=0.58","Reflections=0.4");put("LampLight=0.75","LampLight=bright");put("Mode=DLAA","Mode=Quality");
 {std::ofstream f(ini,std::ios::binary);f<<text;}
 run(2500);
 check(SUCCEEDED(swap->ResizeBuffers(0,1600,900,DXGI_FORMAT_UNKNOWN,0)),"resize");
 run(11000);
 const auto log=read(logFile);
 const auto has=[&](const char* s){return log.find(s)!=log.npos;};
 check(has("Garden RT "),"version");
 check(!has("game unknown")&&!has("another game version"),"knows the version of the game");
 check(has("system: Windows ")&&has("driver "),"system and graphics card");
 check(has("start: picture 1280x720")&&has("start: picture 1600x900"),"starts again after a resize, in the same file");
 check(has("Mode=DLAA RayTracing=1")&&has("Reflections=0.4"),"settings are read again while it runs");
 check(has("LampLight=bright ignored"),"says which setting is wrong");
 check(has("Mode changes with the installer"),"Mode waits for a restart");
 check(has("== report: regular")&&has("speed fps="),"counters");
 check(!has(":\\"),"no paths in the log");
 std::printf("%s\n",failed?"FAILED":"passed, now the exit");
 std::fflush(stdout);
 return failed; // the swap chain and the device are still alive for ReShade, like in the game
}
