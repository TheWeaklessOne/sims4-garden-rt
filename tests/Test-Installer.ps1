# Runs the installer of this repository against a made-up PC in build\fake. The real game is
# only read: two .sgr files and five tables are copied from it. Takes about four minutes.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tests\Test-Installer.ps1 -RealGame "D:\Games\The Sims 4"
# The three downloads are taken from -Cache: ReShade_Setup_6.9.1_Addon.exe, ReShade_Setup_6.9.1.exe, nvngx_dlss.dll.
param([Parameter(Mandatory)][string]$RealGame, [string]$Package = '', [string]$Cache = '', [string]$Only = '', [string]$Part = '')
Set-StrictMode -Version 2; $ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent; if (-not $Package) { $Package = $repo }; if (-not $Cache) { $Cache = Join-Path $repo 'downloads' }
$env:GARDENRT_NOPAUSE = '1'
$root = Join-Path $repo "build\fake$Part"; function Clear-Fake { if ([IO.Directory]::Exists($root)) { & icacls $root /remove:d '*S-1-1-0' /T /C /Q | Out-Null; & attrib -R "$root\*" /S /D; [IO.Directory]::Delete($root, $true) } }
Clear-Fake
$base = Join-Path $root "PC [1] caf$([char]0xE9) (x)"; $tpl = Join-Path $root 'template'
[void][IO.Directory]::CreateDirectory($base); [void][IO.Directory]::CreateDirectory($tpl)
. (Join-Path $Package 'installer\Tables.ps1')
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
function Build([string]$Out, [string]$Version, [string]$Product, [string]$Target) {
    $cs = "$Out.cs"; [IO.File]::WriteAllText($cs, "using System.Reflection;[assembly:AssemblyFileVersion(`"$Version`")][assembly:AssemblyProduct(`"$Product`")]class P{static void Main(){System.Threading.Thread.Sleep(60000);}}")
    & $csc /nologo /target:$Target "/out:$Out" $cs | Out-Null; if ($LASTEXITCODE) { throw 'csc' }
}
$exe = "$tpl\TS4_x64.exe"; Build $exe '1.130.87.1020' 'TS4' exe
$exeNew = "$tpl\newer.exe"; Build $exeNew '1.131.10.1020' 'TS4' exe
$foreign = "$tpl\foreign.dll"; Build $foreign '1.0.0.0' 'Other' library
$oldRS = "$tpl\old.dll"; Build $oldRS '6.5.0.0' 'ReShade' library
$newRS = "$tpl\new.dll"; Build $newRS '6.10.0.0' 'ReShade' library
$tables = "$tpl\tables.package"; $g = @(); $d = @()
foreach ($x in '295874', '33A053', '6EE320', 'E2451B', 'B2600F') { $g += [Convert]::ToUInt32($x, 16); $d += , (Read-GameTable $RealGame $x) }
[GardenTables]::Write($tables, [uint32[]]$g, [byte[][]]$d)
$setup = Join-Path $Cache 'ReShade_Setup_6.9.1_Addon.exe'; $signed = Join-Path $Cache 'ReShade_Setup_6.9.1.exe'; $ngx = Join-Path $Cache 'nvngx_dlss.dll'
$Want = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'expected.json')) | ConvertFrom-Json

function New-Game([string]$Dir) {
    [void][IO.Directory]::CreateDirectory("$Dir\Game\Bin"); [void][IO.Directory]::CreateDirectory("$Dir\Data\Client")
    [IO.File]::Copy($exe, "$Dir\Game\Bin\TS4_x64.exe")
    foreach ($n in 'GraphicsRules.sgr', 'Ts4CommonRules.sgr') { [IO.File]::Copy("$RealGame\Game\Bin\$n", "$Dir\Game\Bin\$n") }
    [IO.File]::Copy($tables, "$Dir\Data\Client\ClientDeltaBuild0.package")
}
$script:num = 0
# A PC with Steam on one drive, the game in a second library, and a Spanish profile in moved Documents.
function New-Pc {
    $script:num++; $r = Join-Path $base "pc$($script:num)"; $lib = "$r\Second drive\SteamLibrary"
    $pc = @{ root = $r; game = "$lib\steamapps\common\The Sims 4"; profile = "$r\Moved Documents\Electronic Arts\Los Sims 4"; state = "$r\AppData\GardenRT"; pack = "$r\Downloads\GardenRT"; places = "$r\places.json" }
    New-Game $pc.game; $pc.bin = "$($pc.game)\Game\Bin"
    [void][IO.Directory]::CreateDirectory("$($pc.profile)\Mods"); [void][IO.Directory]::CreateDirectory("$r\AppData"); [void][IO.Directory]::CreateDirectory("$r\Steam\steamapps")
    [IO.File]::WriteAllText("$($pc.profile)\Options.ini", "[options]`r`nmodsdisabled = 0`r`nscriptmodsenabled = 1`r`nforcedx9 = 0`r`n")
    [IO.File]::WriteAllText("$($pc.profile)\Mods\Resource.cfg", "Priority 500`r`n")
    [IO.File]::WriteAllText("$r\Steam\steamapps\libraryfolders.vdf", "`"libraryfolders`"`n{`n`t`"0`"`n`t{`n`t`t`"path`"`t`t`"$("$r\Steam" -replace '\\','\\')`"`n`t}`n`t`"1`"`n`t{`n`t`t`"path`"`t`t`"$($lib -replace '\\','\\')`"`n`t}`n}`n")
    [IO.File]::WriteAllText("$lib\steamapps\appmanifest_1222670.acf", "`"AppState`"`n{`n`t`"installdir`"`t`t`"The Sims 4`"`n`t`"buildid`"`t`t`"27402457`"`n}`n")
    [void][IO.Directory]::CreateDirectory($pc.pack)
    foreach ($n in 'INSTALL.cmd', 'UNINSTALL.cmd', 'REPORT.cmd', 'garden-rt.ps1', 'manifest.json') { [IO.File]::Copy((Join-Path $Package $n), (Join-Path $pc.pack $n)) }
    foreach ($n in 'installer', 'payload') { & robocopy (Join-Path $Package $n) (Join-Path $pc.pack $n) /E /NJH /NJS /NFL /NDL /NP | Out-Null }
    [IO.File]::Copy($setup, "$($pc.pack)\ReShade_Setup_6.9.1_Addon.exe"); [IO.File]::Copy($ngx, "$($pc.pack)\nvngx_dlss.dll")
    Places $pc @{}
    return $pc
}
function Places($pc, $Change) {
    $p = @{ registry = @(); steam = @("$($pc.root)\Steam"); folders = @(); documents = "$($pc.root)\Moved Documents" }
    foreach ($k in $Change.Keys) { $p[$k] = $Change[$k] }
    [IO.File]::WriteAllText($pc.places, (ConvertTo-Json $p))
}
function Same($pc, [string]$Before) {
    $now = Snap $pc; if ($now -ceq $Before) { return $true }
    Compare-Object ($Before -split "`n") ($now -split "`n") | ForEach-Object { Write-Host "        $($_.SideIndicator) $($_.InputObject)" }; return $false
}
function Snap($pc) {
    $o = New-Object Collections.Generic.List[string]
    foreach ($top in "$($pc.root)\Second drive", "$($pc.root)\Moved Documents", "$($pc.root)\AppData") {
        foreach ($d in [IO.Directory]::GetDirectories($top, '*', 'AllDirectories')) { $o.Add("D $d") }
        foreach ($f in [IO.Directory]::GetFiles($top, '*', 'AllDirectories')) {
            $i = New-Object IO.FileInfo $f
            $o.Add("F $f $((Get-FileHash -LiteralPath $f).Hash) $($i.LastWriteTimeUtc.Ticks) $($i.Attributes)")
        }
    }
    return ($o | Sort-Object) -join "`n"
}
$script:answer = ''
function Run($pc, [string]$What, [string[]]$More = @()) {
    $cmd = "$($pc.pack)\$What.cmd"
    $line = '/d /s /c ""' + $cmd + '" -StateDir "' + $pc.state + '" -TestPlaces "' + $pc.places + '" ' + (($More | ForEach-Object { if ($_ -match '^-') { $_ } else { "`"$_`"" } }) -join ' ') + '"'
    $i = New-Object Diagnostics.ProcessStartInfo "$env:WINDIR\System32\cmd.exe", $line
    $i.UseShellExecute = $false; $i.RedirectStandardOutput = $true; $i.RedirectStandardError = $true; $i.RedirectStandardInput = $true; $i.CreateNoWindow = $true
    $p = [Diagnostics.Process]::Start($i); if ($script:answer) { $p.StandardInput.WriteLine($script:answer) }; $p.StandardInput.Close(); $e = $p.StandardError.ReadToEndAsync(); $t = $p.StandardOutput.ReadToEnd(); $p.WaitForExit()
    $script:out = $t + $e.Result; $script:code = $p.ExitCode
}
# The script itself, as an agent calls it.
function Tool($pc, [string]$Action, [string]$Value = '') {
    $script:out = (& powershell -NoProfile -ExecutionPolicy Bypass -File "$($pc.pack)\garden-rt.ps1" $Action $Value -StateDir $pc.state -TestPlaces $pc.places 2>&1 | Out-String); $script:code = $LASTEXITCODE
}
$script:bad = 0; $script:good = 0
function Check([string]$Name, [bool]$Ok) {
    if ($Ok) { $script:good++; Write-Host "  ok    $Name" } else { $script:bad++; Write-Host "  FAIL  $Name" -ForegroundColor Red; Write-Host ($script:out -replace '(?m)^', '        ') }
}
function Says([string]$Text) { return $script:out.Contains($Text) }
function Sha([string]$P) { if ([IO.File]::Exists($P)) { (Get-FileHash -LiteralPath $P).Hash } else { '-' } }
# expected.json has the hashes of what the installer makes out of the files of this game version.
function SetOk($pc, [string]$Mode, [string[]]$Skip = @()) {
    $r = $true; $rows = @()
    foreach ($p in $Want.files.PSObject.Properties) { $rows += , @($p.Name, $p.Value) }
    $rows += , @('profile\ConfigOverride\GraphicsRules.sgr', $Want.rules.$Mode)
    foreach ($n in 'garden-rt.addon64', 'ReShade.ini', 'ReShadePreset.ini') { $rows += , @("bin\$n", (Sha "$Package\payload\$n")) }
    $rows += , @('profile\Mods\GardenLamps\GardenLamps.ts4script', (Sha "$Package\payload\GardenLamps.ts4script"))
    foreach ($row in $rows) {
        if ($Skip -contains (Split-Path $row[0] -Leaf)) { continue }
        $to = $row[0] -replace '^bin', $pc.bin.Replace('$', '$$') -replace '^profile', $pc.profile.Replace('$', '$$')
        if ((Sha $to) -ne $row[1]) { Write-Host "        differs: $to"; $r = $false }
    }
    $ini = "$($pc.bin)\GardenRT\garden-rt.ini"
    if (-not [IO.File]::Exists($ini) -or [IO.File]::ReadAllText($ini) -notmatch "(?m)^Mode=$Mode\r?$") { Write-Host "        no Mode=$Mode in garden-rt.ini"; $r = $false }
    return $r
}
$script:index = 0
function Case([string]$Name, [scriptblock]$Body) { if ($Only -and $Name -notmatch $Only) { return }; $script:index++; if ($Part) { $k, $n = $Part -split '-'; if ($script:index % $n -ne $k % $n) { return } }; Write-Host $Name; $pc = New-Pc; & $Body $pc }
function Refused($pc, [string]$Before, [string]$Text) { Check "refused: $Text" ($script:code -eq 1 -and (Says $Text) -and -not (Says 'ScriptStackTrace') -and $script:out -notmatch 'at <ScriptBlock>|line \d+') ; Check 'nothing changed' (Same $pc $Before) }

# The DLL out of the ReShade setup, taken with the installer itself.
$first = New-Pc; Run $first Install '-Mode', 'DLAA'; if ($code) { Write-Host $out; exit 1 }
$dll691 = "$tpl\reshade691.dll"; [IO.File]::Copy("$($first.bin)\dxgi.dll", $dll691)
function Set-Url($pc, [string]$Key, [string]$Url) { $m = [IO.File]::ReadAllText("$($pc.pack)\manifest.json") | ConvertFrom-Json; $m.downloads.$Key.url = $Url; [IO.File]::WriteAllText("$($pc.pack)\manifest.json", (ConvertTo-Json $m -Depth 6)) }
function As-Url([string]$Path) { return ([Uri]$Path).AbsoluteUri }

foreach ($m in 'DLAA', 'Quality', 'Balanced') {
    Case "clean PC, $m" { param($pc) $b = Snap $pc
        Run $pc Install '-Mode', $m; Check 'installs' ($code -eq 0 -and (Says "installed, mode $m")); Check 'no warnings' ($out -notmatch '(?m)^! ')
        Check 'files are the expected ones' (SetOk $pc $m)
        Run $pc Uninstall; Check 'uninstalls' ($code -eq 0); Check 'tree is identical: content, time, attributes' (Same $pc $b) }
}
Case 'no mode given, Enter' { param($pc) Run $pc Install; Check 'takes DLAA' ($code -eq 0 -and (SetOk $pc 'DLAA')) }
Case 'earlier files are there' { param($pc)
    [void][IO.Directory]::CreateDirectory("$($pc.profile)\ConfigOverride"); $r = "$($pc.profile)\ConfigOverride\GraphicsRules.sgr"
    [IO.File]::WriteAllText($r, 'my own rules'); [IO.File]::SetAttributes($r, 'ReadOnly'); [IO.File]::SetLastWriteTimeUtc("$($pc.bin)\GraphicsRules.sgr", [datetime]'2024-01-02')
    foreach ($n in 'ReShade.ini', 'ReShade.log', 'ReShadePreset.ini') { [IO.File]::WriteAllText("$($pc.bin)\$n", "old $n") }
    $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; Check 'installs' ($code -eq 0 -and (SetOk $pc 'DLAA')); Check 'says what it replaces' (Says 'a copy is kept')
    [IO.File]::WriteAllText("$($pc.bin)\ReShade.log1", 'log'); foreach ($n in 'garden-rt.log', 'garden-rt.1.log', 'nvsdk_ngx.log') { [IO.File]::WriteAllText("$($pc.bin)\GardenRT\logs\$n", 'log') }
    [IO.File]::WriteAllText("$($pc.profile)\Mods\GardenLamps\garden-lamps.log", 'log'); [IO.File]::AppendAllText("$($pc.bin)\ReShade.ini", 'changed by ReShade'); [IO.File]::AppendAllText("$($pc.bin)\GardenRT\garden-rt.ini", '# mine')
    Run $pc Uninstall; Check 'tree is identical after logs and changed inis' ($code -eq 0 -and (Same $pc $b)) }
Case 'mode change and update' { param($pc) $b = Snap $pc
    Run $pc Install '-Mode', 'DLAA'; Run $pc Install '-Mode', 'Balanced'; Check 'second install' ($code -eq 0 -and (SetOk $pc 'Balanced'))
    Run $pc Install; Check 'keeps the mode' ($code -eq 0 -and (SetOk $pc 'Balanced')); Run $pc Uninstall; Check 'tree is identical' (Same $pc $b)
    Run $pc Uninstall; Check 'second uninstall is harmless' ($code -eq 0 -and (Says 'is not installed') -and (Same $pc $b)) }
Case 'foreign dxgi.dll' { param($pc) [IO.File]::Copy($foreign, "$($pc.bin)\dxgi.dll"); $b = Snap $pc
    Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'Another mod already uses dxgi.dll'
    Run $pc Install '-Mode', 'DLAA', '-ReplaceDxgi'; Check 'replaced on request' ($code -eq 0 -and (SetOk $pc 'DLAA')); Run $pc Install '-Mode', 'Quality'; Refused $pc (Snap $pc) 'Another mod already uses dxgi.dll'
    Check 'the installed version still works' (SetOk $pc 'DLAA'); Run $pc Uninstall; Check 'foreign dxgi.dll is back' (Same $pc $b) }
Case 'ReShade with add-on support is there' { param($pc) [IO.File]::Copy($dll691, "$($pc.bin)\dxgi.dll"); [IO.File]::WriteAllText("$($pc.bin)\ReShade.ini", "[ADDON]`r`nAddonPath=.\addons`r`n"); [IO.File]::WriteAllText("$($pc.bin)\ReShadePreset.ini", 'my preset'); [IO.File]::Delete("$($pc.pack)\ReShade_Setup_6.9.1_Addon.exe"); $b = Snap $pc
    Run $pc Install '-Mode', 'DLAA'; Check 'stays with its settings' ($code -eq 0 -and (Says 'stays, with its settings') -and [IO.File]::ReadAllText("$($pc.bin)\ReShadePreset.ini") -eq 'my preset'); Check 'warns about AddonPath' (Says 'loads add-ons from')
    Check 'the rest is installed' (SetOk $pc 'DLAA' 'ReShade.ini', 'ReShadePreset.ini'); Run $pc Uninstall; Check 'tree is identical' (Same $pc $b) }
Case 'newer ReShade' { param($pc) [IO.File]::Copy($newRS, "$($pc.bin)\dxgi.dll"); Run $pc Install '-Mode', 'DLAA'; Check 'stays' ($code -eq 0 -and (Says 'ReShade   6.10.0.0 is already there')) }
Case 'older ReShade' { param($pc) [IO.File]::Copy($oldRS, "$($pc.bin)\dxgi.dll"); $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'is older than 6.9.1' }
Case 'ReShade as d3d11.dll' { param($pc) [IO.File]::Copy($dll691, "$($pc.bin)\d3d11.dll"); $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; Check 'no second ReShade' ($code -eq 0 -and -not [IO.File]::Exists("$($pc.bin)\dxgi.dll")); Run $pc Install '-Mode', 'Quality'; Check 'also after a mode change' ($code -eq 0 -and -not [IO.File]::Exists("$($pc.bin)\dxgi.dll")); Run $pc Uninstall; Check 'tree is identical' (Same $pc $b) }
Case 'signed ReShade without add-ons' { param($pc) $b = Snap $pc; Run $pc Install '-Mode', 'DLAA', '-ReShade', $signed; Refused $pc $b 'without full add-on support' }
Case 'missing or wrong downloads' { param($pc) $b = Snap $pc
    Run $pc Install '-Mode', 'DLAA', '-ReShade', $exe; Refused $pc $b 'is not a ReShade setup'
    Run $pc Install '-Mode', 'DLAA', '-Dlss', $foreign; Refused $pc $b 'has no valid NVIDIA signature' }
Case 'automatic downloads' { param($pc) [IO.File]::Delete("$($pc.pack)\nvngx_dlss.dll"); [IO.File]::Delete("$($pc.pack)\ReShade_Setup_6.9.1_Addon.exe"); $b = Snap $pc
    Set-Url $pc 'reshade' (As-Url $setup); Set-Url $pc 'dlss' 'http://127.0.0.1:9/nvngx_dlss.dll'; Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'The download failed'; Check 'says where to get the file' (Says 'put it next to INSTALL.cmd')
    Set-Url $pc 'dlss' (As-Url $foreign); Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'another file than expected'; Check 'does not keep it' (@([IO.Directory]::GetFiles("$($pc.pack)\downloads", 'nvngx*')).Count -eq 0)
    Set-Url $pc 'dlss' (As-Url $ngx); Run $pc Install '-Mode', 'DLAA'; Check 'downloads and installs' ($code -eq 0 -and (SetOk $pc 'DLAA'))
    foreach ($k in 'reshade', 'dlss') { Set-Url $pc $k 'http://127.0.0.1:9/x' }; Run $pc Install '-Mode', 'Quality'; Check 'second time without a network' ($code -eq 0 -and (SetOk $pc 'Quality')); Run $pc Uninstall; Check 'tree is identical' (Same $pc $b) }
Case 'damaged package' { param($pc) $b = Snap $pc; [IO.File]::AppendAllText("$($pc.pack)\payload\garden-rt.addon64", 'x'); Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'is not the file of this release'
    [IO.File]::Delete("$($pc.pack)\payload\garden-rt.addon64"); Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'An antivirus program may have removed the file' }
Case 'mode command' { param($pc) $b = Snap $pc; Tool $pc mode Quality; Check 'needs an installation' ($code -eq 1 -and (Says 'is not installed') -and (Same $pc $b)); Run $pc Install '-Mode', 'DLAA'
    $ini = "$($pc.bin)\GardenRT\garden-rt.ini"; [IO.File]::WriteAllText($ini, ([IO.File]::ReadAllText($ini) -replace 'Reflections=0.58', 'Reflections=0.4'))
    Tool $pc mode Balanced; Check 'changes both files' ($code -eq 0 -and (SetOk $pc 'Balanced')); Check 'keeps other settings' ([IO.File]::ReadAllText($ini).Contains('Reflections=0.4'))
    Tool $pc status; Check 'status' ($code -eq 0 -and (Says 'mode Balanced') -and -not (Says 'changed ') -and -not (Says 'missing '))
    Run $pc Install; Check 'an update keeps mode and settings' ($code -eq 0 -and (SetOk $pc 'Balanced') -and [IO.File]::ReadAllText($ini).Contains('Reflections=0.4'))
    [IO.File]::WriteAllText("$($pc.profile)\ConfigOverride\GraphicsRules.sgr", 'other mod'); $s = Snap $pc; Tool $pc mode DLAA; Refused $pc $s 'was changed by something else'; Run $pc Install '-Mode', 'DLAA'; Check 'INSTALL.cmd repairs it' ($code -eq 0 -and (SetOk $pc 'DLAA')) }
Case 'problem report' { param($pc) Run $pc Install '-Mode', 'DLAA'
    $was = $env:USERPROFILE; $env:USERPROFILE = "$env:PUBLIC\..\oldname"; $secret = "$env:USERPROFILE\x C:\Users\$env:USERNAME\thing by $env:USERNAME on $env:COMPUTERNAME"; [IO.File]::WriteAllText("$($pc.bin)\GardenRT\logs\garden-rt.log", "hello $secret"); [IO.File]::WriteAllText("$($pc.profile)\lastException.txt", 'boom')
    $hold = New-Object IO.FileStream "$($pc.bin)\GardenRT\logs\garden-rt.log", 'Open', 'ReadWrite', 'Read'
    try { Run $pc Report '-Out', $pc.root } finally { $hold.Dispose(); $env:USERPROFILE = $was }
    $z = @([IO.Directory]::GetFiles($pc.root, 'GardenRT-report-*.zip')); Check 'writes one zip' ($code -eq 0 -and $z.Count -eq 1)
    Add-Type -AssemblyName System.IO.Compression.FileSystem; $x = "$($pc.root)\unzipped"; [IO.Compression.ZipFile]::ExtractToDirectory($z[0], $x)
    $names = @([IO.Directory]::GetFiles($x) | ForEach-Object { Split-Path $_ -Leaf }); foreach ($n in 'report.txt', 'garden-rt.log', 'garden-rt.ini', 'lastException.txt') { Check "has $n" ($names -contains $n) }
    $all = ''; foreach ($f in [IO.Directory]::GetFiles($x)) { $all += [IO.File]::ReadAllText($f) }
    Check 'names of the user and the PC are gone' ($all -notmatch 'oldname' -and $all -notmatch [regex]::Escape($env:USERNAME) -and $all -notmatch [regex]::Escape($env:COMPUTERNAME)); $r = [IO.File]::ReadAllText("$x\report.txt"); Check 'every section worked' ($r -notmatch 'not available|could not read'); Write-Host ($r -replace '(?m)^', '        | ') }
Case 'report without an installation' { param($pc) Run $pc Report '-Out', $pc.root; $z = @([IO.Directory]::GetFiles($pc.root, 'GardenRT-report-*.zip')); Check 'works' ($code -eq 0 -and $z.Count -eq 1)
    Add-Type -AssemblyName System.IO.Compression.FileSystem; $x = "$($pc.root)\unzipped"; [IO.Compression.ZipFile]::ExtractToDirectory($z[0], $x); $r = [IO.File]::ReadAllText("$x\report.txt")
    Check 'every section worked' ($r.Contains('not installed') -and $r.Contains('scriptmodsenabled') -and $r -notmatch 'not available|could not read|not recognized') }
Case 'game is running' { param($pc) $l = "$($pc.bin)\TS4_Launcher_x64.exe"; [IO.File]::Copy($exe, $l); $b = Snap $pc
    $i = New-Object Diagnostics.ProcessStartInfo $l; $i.UseShellExecute = $false; $i.CreateNoWindow = $true; $p = [Diagnostics.Process]::Start($i)
    try { Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'is running' } finally { $p.Kill(); $p.WaitForExit() }
    Run $pc Install '-Mode', 'DLAA'; $s = Snap $pc; $p = [Diagnostics.Process]::Start($i)
    try { Run $pc Uninstall; Refused $pc $s 'is running' } finally { $p.Kill(); $p.WaitForExit() }
    Run $pc Uninstall; Check 'tree is identical' (Same $pc $b) }
Case 'other game version' { param($pc) [IO.File]::Copy($exeNew, "$($pc.bin)\TS4_x64.exe", $true); Run $pc Install '-Mode', 'DLAA'; Check 'warns and installs' ($code -eq 0 -and (Says 'was only tested with 1.130.87.1020')) }
Case 'other GraphicsRules' { param($pc) $r = "$($pc.bin)\GraphicsRules.sgr"; [IO.File]::WriteAllText($r, ([IO.File]::ReadAllText($r) -replace 'ShadowMapSize 2048', 'ShadowMapSize 3000' -replace '(ShadowMapSize\s+)2048', '${1}3000')); $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'needs a newer Garden RT' }
Case 'other light tables' { param($pc) $t = "$($pc.game)\Data\Client\ClientDeltaBuild0.package"; [IO.File]::Delete($t); [GardenTables]::Write($t, [uint32[]]@($g[0]), [byte[][]]@(, $d[0])); $b = Snap $pc
    Run $pc Install '-Mode', 'DLAA'; Check 'installs without them and says so' ($code -eq 0 -and (Says 'GardenLight is left out') -and (Says 'GardenInterior is left out')); Run $pc Uninstall; Check 'tree is identical' (Same $pc $b) }
Case 'file is locked halfway' { param($pc) [void][IO.Directory]::CreateDirectory("$($pc.bin)\GardenRT"); $c = "$($pc.bin)\GardenRT\garden-rt.ini"; [IO.File]::WriteAllText($c, 'old'); [IO.File]::SetAttributes($c, 'ReadOnly'); $b = Snap $pc
    $f = New-Object IO.FileStream $c, 'Open', 'Read', 'Read'; try { Run $pc Install '-Mode', 'DLAA' } finally { $f.Dispose() }
    Refused $pc $b 'The changes were taken back' }
Case 'antivirus holds a file for a moment' { param($pc) [void][IO.Directory]::CreateDirectory("$($pc.bin)\GardenRT"); $c = "$($pc.bin)\GardenRT\garden-rt.ini"; [IO.File]::WriteAllText($c, 'old'); $b = Snap $pc
    $hold = [PowerShell]::Create().AddScript('param($c) $f = New-Object IO.FileStream $c, "Open", "Read", "Read"; Start-Sleep 5; $f.Dispose()').AddArgument($c); $h = $hold.BeginInvoke()
    Run $pc Install '-Mode', 'DLAA'; $waited = $h.IsCompleted; [void]$hold.EndInvoke($h); Check 'the lock was really in the way' $waited; Check 'waits and installs' ($code -eq 0 -and (SetOk $pc 'DLAA')); Run $pc Uninstall; Check 'tree is identical' (Same $pc $b) }
Case 'uninstall is stopped halfway' { param($pc) $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'
    $f = New-Object IO.FileStream "$($pc.bin)\garden-rt.addon64", 'Open', 'Read', 'Read'; try { Run $pc Uninstall; Check 'reports the failure' ($code -eq 1) } finally { $f.Dispose() }
    Run $pc Uninstall; Check 'second run finishes, tree is identical' ($code -eq 0 -and (Same $pc $b)) }
Case 'file changed by somebody else later' { param($pc) $r = "$($pc.profile)\ConfigOverride\GraphicsRules.sgr"; [void][IO.Directory]::CreateDirectory((Split-Path $r)); [IO.File]::WriteAllText($r, 'before')
    Run $pc Install '-Mode', 'DLAA'; [IO.File]::WriteAllText($r, 'newer mod'); Run $pc Uninstall
    $k = @([IO.Directory]::GetDirectories("$($pc.root)\AppData")); Check 'is left alone, the earlier one is kept' ($code -eq 0 -and [IO.File]::ReadAllText($r) -eq 'newer mod' -and $k.Count -eq 1 -and [IO.File]::ReadAllText(@([IO.Directory]::GetFiles("$($k[0])\backup", '*GraphicsRules.sgr'))[0]) -eq 'before'); Check 'the rest is gone' (-not [IO.File]::Exists("$($pc.bin)\dxgi.dll")) }
Case 'no right to write' { param($pc) $b = Snap $pc; & icacls $pc.bin /deny '*S-1-1-0:(WD,AD)' /Q | Out-Null
    try { Run $pc Install '-Mode', 'DLAA' } finally { & icacls $pc.bin /remove:d '*S-1-1-0' /Q | Out-Null }
    Refused $pc $b 'No permission to write' }
Case 'finding the game' { param($pc) $ea = "$($pc.root)\EA Games\The Sims 4"; New-Game $ea
    Places $pc @{ steam = @(); registry = @("$ea\") }; Run $pc Install '-Mode', 'DLAA'; Check 'EA app, registry' ($code -eq 0 -and [IO.File]::Exists("$ea\Game\Bin\garden-rt.addon64")); Run $pc Uninstall
    Places $pc @{ steam = @(); folders = @($ea) }; Run $pc Install '-Mode', 'DLAA'; Check 'EA app, default folder' ($code -eq 0 -and (Says $ea)); Run $pc Uninstall
    $b = Snap $pc; Places $pc @{ registry = @($ea) }; Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'Several copies of the game'
    Run $pc Install '-Mode', 'DLAA', '-Game', "$($pc.game)\Game\Bin"; Check '-Game, also with a subfolder' ($code -eq 0 -and (SetOk $pc 'DLAA'))
    $s = Snap $pc; Run $pc Install '-Mode', 'DLAA', '-Game', $ea; Refused $pc $s 'Run UNINSTALL.cmd first'; Run $pc Uninstall
    Places $pc @{ steam = @() }; Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'was not found' }
Case 'finding the profile' { param($pc) $two = "$($pc.root)\Moved Documents\Electronic Arts\The Sims 4"; [void][IO.Directory]::CreateDirectory("$two\Mods"); [IO.File]::Copy("$($pc.profile)\Options.ini", "$two\Options.ini"); [void][IO.Directory]::CreateDirectory("$($pc.root)\Moved Documents\Electronic Arts\The Sims 3")
    $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'Several Sims 4 folders'
    Run $pc Install '-Mode', 'DLAA', '-UserFolder', $pc.profile; Check '-UserFolder' ($code -eq 0 -and (SetOk $pc 'DLAA')); Run $pc Uninstall
    [IO.Directory]::Delete($two, $true); [IO.File]::Delete("$($pc.profile)\Options.ini"); $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; Refused $pc $b 'Start the game once' }
Case 'game options and other mods' { param($pc) [IO.File]::WriteAllText("$($pc.profile)\Options.ini", "[options]`r`nmodsdisabled = 1`r`nscriptmodsenabled = 0`r`nforcedx9 = 1`r`n"); [void][IO.Directory]::CreateDirectory("$($pc.profile)\Mods\Other"); [IO.File]::Copy($tables, "$($pc.profile)\Mods\Other\light.package"); [IO.File]::WriteAllText("$($pc.profile)\Mods\Other\broken.package", 'x')
    Run $pc Install '-Mode', 'DLAA'; Check 'three warnings' ($code -eq 0 -and (Says 'Mods are switched off') -and (Says 'set to DirectX 9') -and (Says 'Other\light.package changes the same light settings')) }
Case 'started inside the zip' { param($pc) [IO.Directory]::Delete("$($pc.pack)\installer", $true); $b = Snap $pc; Run $pc Install; Refused $pc $b 'Extract the whole zip' }
Case 'mode menu on a second start' { param($pc) $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; $script:answer = '2'
    try { Run $pc Install } finally { $script:answer = '' }
    Check 'asks and changes the mode' ($code -eq 0 -and (Says 'Installed now: DLAA') -and (SetOk $pc 'Quality')); Run $pc Uninstall; Check 'tree is identical' (Same $pc $b) }
Case 'own ReShade settings' { param($pc) $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'
    [IO.File]::WriteAllText("$($pc.bin)\ReShadePreset.ini", 'Techniques=Mine'); [IO.File]::AppendAllText("$($pc.bin)\ReShade.ini", '; my keys'); Run $pc Install '-Mode', 'Quality'
    Check 'survive a mode change' ($code -eq 0 -and (SetOk $pc 'Quality' 'ReShade.ini', 'ReShadePreset.ini') -and [IO.File]::ReadAllText("$($pc.bin)\ReShadePreset.ini") -eq 'Techniques=Mine' -and [IO.File]::ReadAllText("$($pc.bin)\ReShade.ini").Contains('my keys'))
    [IO.File]::WriteAllText("$($pc.bin)\ReShadePreset.ini", 'Techniques=Later'); Run $pc Uninstall; $k = @([IO.Directory]::GetFiles("$($pc.root)\AppData", '*ReShadePreset.ini'))
    Check 'the changed preset is kept and named' ($code -eq 0 -and $k.Count -eq 1 -and (Says $k[0]) -and [IO.File]::ReadAllText($k[0]) -eq 'Techniques=Later'); [IO.File]::Delete($k[0]); Check 'the rest is identical' (Same $pc $b) }
Case 'player updated our ReShade' { param($pc) Run $pc Install '-Mode', 'DLAA'; [IO.File]::Copy($newRS, "$($pc.bin)\dxgi.dll", $true); [IO.File]::WriteAllText("$($pc.bin)\ReShadePreset.ini", 'Techniques=Mine')
    Run $pc Install '-Mode', 'Quality'; Check 'stays with its settings' ($code -eq 0 -and (Sha "$($pc.bin)\dxgi.dll") -eq (Sha $newRS) -and [IO.File]::ReadAllText("$($pc.bin)\ReShadePreset.ini") -eq 'Techniques=Mine' -and [IO.File]::Exists("$($pc.bin)\ReShade.ini"))
    Run $pc Uninstall; Check 'also after removal' ($code -eq 0 -and (Sha "$($pc.bin)\dxgi.dll") -eq (Sha $newRS) -and [IO.File]::Exists("$($pc.bin)\ReShadePreset.ini") -and -not [IO.File]::Exists("$($pc.bin)\garden-rt.addon64")) }
Case 'game folder was moved' { param($pc) [void][IO.Directory]::CreateDirectory("$($pc.bin)\GardenRT"); [IO.File]::WriteAllText("$($pc.bin)\GardenRT\garden-rt.ini", 'old'); $new = "$($pc.root)\Second drive\Other\The Sims 4"; [void][IO.Directory]::CreateDirectory((Split-Path $new)); [IO.Directory]::Move($pc.game, $new); $b = Snap $pc; [IO.Directory]::Move($new, $pc.game)
    Run $pc Install '-Mode', 'DLAA'; [IO.Directory]::Move($pc.game, $new); Places $pc @{ steam = @(); registry = @($new) }; $was = $pc.game; $pc.game = $new; $pc.bin = "$new\Game\Bin"
    Run $pc Install '-Mode', 'Quality'; Check 'install follows it' ($code -eq 0 -and (SetOk $pc 'Quality')); Run $pc Uninstall; Check 'tree is identical' ($code -eq 0 -and (Same $pc $b) -and -not [IO.Directory]::Exists($was)) }
Case 'game folder is gone' { param($pc) [void][IO.Directory]::CreateDirectory("$($pc.bin)\GardenRT"); $r = "$($pc.profile)\ConfigOverride\GraphicsRules.sgr"; [void][IO.Directory]::CreateDirectory((Split-Path $r)); [IO.File]::WriteAllText($r, 'before'); [IO.File]::WriteAllText("$($pc.bin)\GardenRT\garden-rt.ini", 'old'); Run $pc Install '-Mode', 'DLAA'
    [IO.Directory]::Move($pc.game, "$($pc.root)\unplugged"); Run $pc Uninstall; $k = @([IO.Directory]::GetDirectories("$($pc.root)\AppData"))
    Check 'Documents are put back, copies stay' ($code -eq 0 -and (Says 'The game folder is gone') -and [IO.File]::ReadAllText($r) -eq 'before' -and -not [IO.Directory]::Exists("$($pc.profile)\Mods\Garden") -and -not [IO.Directory]::Exists($pc.game) -and $k.Count -eq 1 -and [IO.Directory]::GetFiles("$($k[0])\backup", '*garden-rt.ini').Count -eq 1) }
Case 'a folder in Mods cannot be read' { param($pc) Run $pc Install '-Mode', 'DLAA'; $l = "$($pc.profile)\Mods\locked"; [void][IO.Directory]::CreateDirectory($l); & icacls $l /deny '*S-1-1-0:(RD)' /Q | Out-Null
    try { Run $pc Install '-Mode', 'Quality'; Check 'warns and installs' ($code -eq 0 -and (Says 'could not be searched') -and (SetOk $pc 'Quality')) } finally { & icacls $l /remove:d '*S-1-1-0' /Q | Out-Null } }
Case 'a backup is held open' { param($pc) [void][IO.Directory]::CreateDirectory("$($pc.bin)\GardenRT"); [IO.File]::WriteAllText("$($pc.bin)\GardenRT\garden-rt.ini", 'old'); $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'
    $f = New-Object IO.FileStream @([IO.Directory]::GetFiles("$($pc.state)\backup"))[0], 'Open', 'Read', 'Read'
    try { Run $pc Uninstall; Check 'removal succeeds and names the folder' ($code -eq 0 -and (Says 'no longer needed') -and [IO.File]::ReadAllText("$($pc.bin)\GardenRT\garden-rt.ini") -eq 'old'); Run $pc Install '-Mode', 'DLAA'; Check 'install asks to close the program' ($code -eq 1 -and (Says 'Another program holds a file')) } finally { $f.Dispose() }
    Run $pc Install '-Mode', 'DLAA'; Check 'then installs' ($code -eq 0 -and (SetOk $pc 'DLAA')) }
Case 'damaged list of files' { param($pc) $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; [IO.File]::WriteAllText("$($pc.state)\install.json", ''); Run $pc Uninstall; Check 'the second list is used' ($code -eq 0 -and (Same $pc $b))
    Run $pc Install '-Mode', 'DLAA'; foreach ($n in 'install.json', 'install.json.copy') { [IO.File]::WriteAllText("$($pc.state)\$n", '') }; $s = Snap $pc; Run $pc Uninstall; Refused $pc $s 'is damaged'; Run $pc Install '-Mode', 'DLAA'; Refused $pc $s 'is damaged' }
Case 'backslash at the end of a folder' { param($pc) $b = Snap $pc; Run $pc Install '-Game', "$($pc.game)\", '-Mode', 'DLAA'; Refused $pc $b 'without a backslash at the end' }
# The list then names a drive that no PC has.
Case 'drive of the game is unplugged and comes back' { param($pc) $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; $away = "$($pc.root)\unplugged"; [IO.Directory]::Move($pc.game, $away)
    $free = @('Q', 'R', 'Y', 'X', 'W' | Where-Object { -not [IO.Directory]::Exists("${_}:\") })[0]; $q = "${free}:\The Sims 4"
    $list = @{}; foreach ($n in 'install.json', 'install.json.copy') { $list[$n] = [IO.File]::ReadAllText("$($pc.state)\$n"); [IO.File]::WriteAllText("$($pc.state)\$n", $list[$n].Replace((ConvertTo-Json $pc.game).Trim('"'), (ConvertTo-Json $q).Trim('"'))) }
    Run $pc Report '-Out', $pc.root; Check 'report works without the drive' ($code -eq 0)
    Run $pc Uninstall; $k = @([IO.Directory]::GetDirectories("$($pc.root)\AppData")); Check 'Documents are put back' ($code -eq 0 -and (Says 'The game folder is gone') -and -not [IO.Directory]::Exists("$($pc.profile)\Mods\Garden") -and $k.Count -eq 1)
    foreach ($n in $list.Keys) { [IO.File]::WriteAllText("$($k[0])\$n", $list[$n]) }; [IO.Directory]::Move($away, $pc.game)
    Run $pc Uninstall; Check 'the second removal finishes, tree is identical' ($code -eq 0 -and (Says 'The game folder is back') -and (Same $pc $b)) }
Case 'Documents were moved' { param($pc) $r = "$($pc.profile)\ConfigOverride\GraphicsRules.sgr"; [void][IO.Directory]::CreateDirectory((Split-Path $r)); [IO.File]::WriteAllText($r, 'before')
    $old = "$($pc.root)\Moved Documents"; $new = "$($pc.root)\Second drive\OneDrive\Documents"; [void][IO.Directory]::CreateDirectory((Split-Path $new)); [IO.Directory]::Move($old, $new); [void][IO.Directory]::CreateDirectory($old); $b = Snap $pc; [IO.Directory]::Delete($old); [IO.Directory]::Move($new, $old)
    Run $pc Install '-Mode', 'DLAA'; [IO.Directory]::Move($old, $new); [void][IO.Directory]::CreateDirectory($old); $s = Snap $pc
    Run $pc Uninstall; Refused $pc $s 'folder in Documents is gone'
    Places $pc @{ documents = $new }; $pc.profile = $pc.profile.Replace($old, $new); Tool $pc mode Quality; Check 'the mode command follows them' ($code -eq 0 -and (SetOk $pc 'Quality')); Run $pc Uninstall; Check 'removal follows them, tree is identical' ($code -eq 0 -and (Same $pc $b)) }
Case 'the Sims 4 folder in Documents was deleted' { param($pc) Run $pc Install '-Mode', 'DLAA'; [IO.Directory]::Delete($pc.profile, $true); Run $pc Uninstall '-Force'; Check 'the game folder is cleaned' ($code -eq 0 -and -not [IO.File]::Exists("$($pc.bin)\dxgi.dll") -and -not [IO.Directory]::Exists("$($pc.bin)\GardenRT") -and -not [IO.Directory]::Exists($pc.profile)) }
Case 'list of files was deleted' { param($pc) $b = Snap $pc; Run $pc Install '-Mode', 'Balanced'; $ini = "$($pc.bin)\GardenRT\garden-rt.ini"; [IO.File]::WriteAllText($ini, ([IO.File]::ReadAllText($ini) -replace 'Reflections=0.58', 'Reflections=0.4')); [IO.File]::WriteAllText("$($pc.bin)\GardenRT\logs\garden-rt.log", 'log')
    [IO.Directory]::Delete($pc.state, $true); $s = Snap $pc; Run $pc Uninstall; Refused $pc $s 'list of installed files is missing'
    Run $pc Install '-Mode', 'Quality'; Check 'install takes the files over' ($code -eq 0 -and (Says 'is taken over') -and (SetOk $pc 'Quality') -and [IO.File]::ReadAllText($ini).Contains('Reflections=0.4')); Run $pc Uninstall; Check 'then removal leaves nothing' ($code -eq 0 -and (Same $pc $b)) }
Case 'failed update keeps the settings' { param($pc) Run $pc Install '-Mode', 'DLAA'; $ini = "$($pc.bin)\GardenRT\garden-rt.ini"; [IO.File]::WriteAllText($ini, ([IO.File]::ReadAllText($ini) -replace 'Reflections=0.58', 'Reflections=0.4')); [IO.File]::WriteAllText("$($pc.bin)\ReShadePreset.ini", 'Techniques=Mine')
    # The old version is already gone when the list turns out to be held by another program.
    $f = New-Object IO.FileStream "$($pc.state)\install.json.copy", 'Open', 'Read', 'Read'; try { Run $pc Install '-Mode', 'Quality' } finally { $f.Dispose() }
    $k = @([IO.Directory]::GetDirectories("$($pc.root)\AppData", '*-settings')); Check 'they are saved and named' ($code -eq 1 -and $k.Count -eq 1 -and (Says $k[0]) -and [IO.File]::ReadAllText("$($k[0])\garden-rt.ini").Contains('Reflections=0.4') -and [IO.File]::ReadAllText("$($k[0])\ReShadePreset.ini") -eq 'Techniques=Mine') }
Case 'AddonPath of another ReShade' { param($pc) [IO.File]::Copy($dll691, "$($pc.bin)\dxgi.dll"); $i = "$($pc.bin)\ReShade.ini"
    [IO.File]::WriteAllText($i, "[ADDON]`r`nAddonPath=C:\Tools\ReShade\addons,.\more`r`n"); Run $pc Install '-Mode', 'DLAA'; Check 'a list of absolute folders warns' ($code -eq 0 -and (Says 'loads add-ons from'))
    [IO.File]::WriteAllText($i, "[ADDON]`r`nAddonPath=.\more,$($pc.bin)`r`n"); Run $pc Install '-Mode', 'DLAA'; Check 'the folder of the game in it is fine' ($code -eq 0 -and -not (Says 'loads add-ons from')) }
Case 'garden-rt.ini without a section' { param($pc) Run $pc Install '-Mode', 'DLAA'; $ini = "$($pc.bin)\GardenRT\garden-rt.ini"; [IO.File]::WriteAllText($ini, ''); Tool $pc mode Quality; Check 'an empty file gets the mode' ($code -eq 0 -and [IO.File]::ReadAllText($ini) -eq "[GardenRT]`r`nMode=Quality`r`n")
    [IO.File]::WriteAllText($ini, "[GardenRT]`r`nReflections=0.4"); Tool $pc mode Balanced; Check 'so does one without Mode' ($code -eq 0 -and [IO.File]::ReadAllText($ini) -eq "[GardenRT]`r`nMode=Balanced`r`nReflections=0.4") }
Case 'logs outside the game folder' { param($pc) $b = Snap $pc; Run $pc Install '-Mode', 'DLAA'; [void][IO.Directory]::CreateDirectory("$($pc.state)-logs"); [IO.File]::WriteAllText("$($pc.state)-logs\garden-rt.log", 'spare text'); Run $pc Report '-Out', $pc.root
    Add-Type -AssemblyName System.IO.Compression.FileSystem; $x = "$($pc.root)\unzipped"; [IO.Compression.ZipFile]::ExtractToDirectory(@([IO.Directory]::GetFiles($pc.root, 'GardenRT-report-*.zip'))[0], $x); Check 'are in the report' ([IO.File]::Exists("$x\spare-garden-rt.log")); Run $pc Uninstall; Check 'and go with the mod' (Same $pc $b) }
if (-not $bad) { Clear-Fake }
Write-Host "$good passed, $bad failed"; exit $bad
