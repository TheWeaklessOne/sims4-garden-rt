@echo off
rem Builds payload\garden-rt.addon64. Needs Visual Studio 2022 or newer with the C++ x64 tools,
rem the Windows 11 SDK and Python 3.9 or newer. Run tools\Update-Manifest.ps1 afterwards.
setlocal
set "ROOT=%~dp0"
set "OUT=%ROOT%build"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (echo The Visual Studio C++ tools are missing & exit /b 1)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
if not exist "%ROOT%external\ngx\nvsdk_ngx_s.lib" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%ROOT%tools\get-dependencies.ps1" || exit /b 1
)
if not exist "%OUT%\obj" mkdir "%OUT%\obj"
if not exist "%ROOT%payload" mkdir "%ROOT%payload"
python -I "%ROOT%tools\bake.py" "%OUT%\generated" || exit /b 1
set "FLAGS=/nologo /std:c++20 /EHsc /O2 /MT /W4 /wd4324 /wd4458 /wd4459 /utf-8 /Brepro /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /external:W0 /external:I "%ROOT%external\reshade" /external:I "%ROOT%external\ngx\include" /I "%OUT%""
cd /d "%OUT%\obj" || exit /b 1
cl /MP %FLAGS% /c "%ROOT%src\addon.cpp" "%ROOT%src\dxr\screen_rt.cpp" "%ROOT%src\ngx\backend.cpp" || exit /b 1
link /nologo /Brepro /dll /entry:GardenEntry /out:"%ROOT%payload\garden-rt.addon64" /implib:"%OUT%\obj\garden-rt.lib" addon.obj screen_rt.obj backend.obj "%ROOT%external\ngx\nvsdk_ngx_s.lib" ^
  advapi32.lib user32.lib d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib version.lib || exit /b 1
echo Built payload\garden-rt.addon64
