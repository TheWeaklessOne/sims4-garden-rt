@echo off
setlocal
if exist "%~dp0garden-rt.ps1" goto run
echo Extract the whole zip into a folder first, then start INSTALL.cmd from there.
set "GARDENRT_RESULT=1"
goto end
:run
rem PowerShell 7 leaves its own module path behind, Windows PowerShell cannot use it.
set "PSModulePath="
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0garden-rt.ps1" install -Ask %*
set "GARDENRT_RESULT=%ERRORLEVEL%"
:end
if "%GARDENRT_NOPAUSE%"=="" pause
exit /b %GARDENRT_RESULT%
