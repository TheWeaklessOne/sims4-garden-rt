# Runs payload\garden-rt.addon64 inside a small D3D11 program with the real ReShade.
# No window is shown and nothing outside build\smoke is touched. Needs the C++ tools, Python,
# and ReShade_Setup_6.9.1_Addon.exe and nvngx_dlss.dll in downloads\ (INSTALL.cmd puts them there).
param([string]$Downloads = (Join-Path (Split-Path $PSScriptRoot) 'downloads'))
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot; $dir = Join-Path $root 'build\smoke'
if (Test-Path $dir) { Remove-Item -LiteralPath $dir -Recurse -Force }
[void][IO.Directory]::CreateDirectory("$dir\GardenRT")
# The setup is a program with a zip behind it. It is only read, never started.
& python -I -c "import sys,zipfile; open(sys.argv[2],'wb').write(zipfile.ZipFile(sys.argv[1]).read('ReShade64.dll'))" "$Downloads\ReShade_Setup_6.9.1_Addon.exe" "$dir\dxgi.dll"
if ($LASTEXITCODE) { exit 1 }
foreach ($n in 'garden-rt.addon64', 'ReShade.ini', 'ReShadePreset.ini') { Copy-Item "$root\payload\$n" $dir }
Copy-Item "$root\payload\garden-rt.ini", "$Downloads\nvngx_dlss.dll" "$dir\GardenRT"
$game = [IO.File]::ReadAllText("$root\manifest.json") | ConvertFrom-Json
[IO.File]::WriteAllText("$dir\smoke.rc", "1 VERSIONINFO FILEVERSION $($game.game.exe -replace '\.', ',') BEGIN END`r`n")
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
[IO.File]::WriteAllText("$dir\make.cmd", "@call `"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul`r`n@cd /d `"%~dp0`"`r`n@rc /nologo smoke.rc && cl /nologo /std:c++20 /EHsc /O2 /MT /W4 `"$PSScriptRoot\smoke.cpp`" /Fe:smoke.exe smoke.res d3d11.lib user32.lib`r`n")
& cmd /d /c "`"$dir\make.cmd`""; if ($LASTEXITCODE) { exit 1 }
$i = New-Object Diagnostics.ProcessStartInfo "$dir\smoke.exe"; $i.WorkingDirectory = $dir; $i.UseShellExecute = $false
$p = [Diagnostics.Process]::Start($i)
if (-not $p.WaitForExit(60000)) { $p.Kill(); Write-Host '  FAIL  hangs'; exit 1 }
Write-Host "  exit code $($p.ExitCode)"; exit $p.ExitCode
