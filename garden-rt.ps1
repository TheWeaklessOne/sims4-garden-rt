<#
Garden RT for The Sims 4. Needs no administrator rights as long as the game folder can be written to.

  .\garden-rt.ps1 install                       DLAA, or the mode that is installed already
  .\garden-rt.ps1 install -Mode Quality         DLAA, Quality or Balanced
  .\garden-rt.ps1 mode Balanced                 change the mode of an installed copy
  .\garden-rt.ps1 status                        what is installed and whether it is intact
  .\garden-rt.ps1 report                        a zip with logs for a problem report
  .\garden-rt.ps1 uninstall                     everything back as it was

  -Game "D:\Games\The Sims 4"                   if the game is not found
  -UserFolder "D:\Docs\Electronic Arts\The Sims 4"
  -ReShade <setup or dll> -Dlss <nvngx_dlss.dll>  use these files instead of a download
  -ReplaceDxgi                                  replace a foreign dxgi.dll, it is kept and comes back
  -Force                                        go on in spite of a failed requirement
#>
param(
    [Parameter(Position = 0)][ValidateSet('install', 'uninstall', 'status', 'mode', 'report')][string]$Action = 'status',
    [Parameter(Position = 1)][ValidateSet('', 'DLAA', 'Quality', 'Balanced')][string]$Mode = '',
    [string]$Game = '', [string]$UserFolder = '', [string]$ReShade = '', [string]$Dlss = '',
    [string]$StateDir = '', [string]$Out = '', [switch]$ReplaceDxgi, [switch]$Force,
    # Used by INSTALL.cmd: ask for the mode.
    [switch]$Ask,
    # For tests on a made-up PC only.
    [string]$TestPlaces = ''
)
Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
$root = $PSScriptRoot
foreach ($n in 'manifest.json', 'installer\Tables.ps1') { if (-not [IO.File]::Exists((Join-Path $root $n))) { Write-Host "$n is missing. Extract the whole zip into a folder first." -ForegroundColor Red; exit 1 } }
. ([IO.Path]::Combine($root, 'installer', 'Tables.ps1'))
$Manifest = [IO.File]::ReadAllText((Join-Path $root 'manifest.json')) | ConvertFrom-Json
$Known = $Manifest.downloads.reshade.dllSha256
$KnownDlss = $Manifest.downloads.dlss.sha256
$MinReShade = [version]'6.9.1'
$Utf8 = New-Object Text.UTF8Encoding $false
if (-not $StateDir) { $StateDir = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'GardenRT' }
$StateDir = [IO.Path]::GetFullPath($StateDir)
$Game = $Game.Trim('"'); $UserFolder = $UserFolder.Trim('"')
$StateFile = Join-Path $StateDir 'install.json'
$StateFiles = $StateFile, "$StateFile.copy"
$SpareLogs = "$StateDir-logs" # the add-on writes here when it cannot write to the game folder

function Stop-Here([string]$Text) { throw [InvalidOperationException]$Text }
function Say([string]$Text) { Write-Host $Text }
function Warn([string]$Text) { Write-Host "! $Text" -ForegroundColor Yellow }
function Demand([bool]$Ok, [string]$Text) {
    if ($Ok) { return }
    if ($Force) { Warn "$Text Going on because of -Force." } else { Stop-Here "$Text Use -Force to install anyway." }
}
# Antivirus programs open a new file for a moment, so a sharing violation gets 5 seconds.
function Invoke-Patient([scriptblock]$What) {
    for ($i = 1; ; $i++) {
        try { return (& $What) }
        catch {
            $e = $_.Exception.GetBaseException()
            if ($i -ge 20 -or -not ($e -is [IO.IOException]) -or ($e.HResult -band 0xFFFF) -notin 32, 33) { throw }
            Start-Sleep -Milliseconds 250
        }
    }
}
function Hash([string]$Path) {
    if (-not [IO.File]::Exists($Path)) { return $null }
    $sha = [Security.Cryptography.SHA256]::Create()
    $f = Invoke-Patient { New-Object IO.FileStream $Path, 'Open', 'Read', 'ReadWrite, Delete' }
    try { return ([BitConverter]::ToString($sha.ComputeHash($f)) -replace '-', '').ToLowerInvariant() } finally { $f.Dispose(); $sha.Dispose() }
}
function Version-Of([string]$Path) {
    $v = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
    return New-Object version $v.FileMajorPart, $v.FileMinorPart, $v.FileBuildPart, $v.FilePrivatePart
}
function Is-ReShade([string]$Path) { return [Diagnostics.FileVersionInfo]::GetVersionInfo($Path).ProductName -eq 'ReShade' }
# Only the build without full add-on support is signed, by a certificate Windows does not trust.
function Is-Signed([string]$Path) { return (Get-AuthenticodeSignature -LiteralPath $Path).Status -ne 'NotSigned' }

# ---- where things are ----

function Get-Places {
    if ($TestPlaces) { return [IO.File]::ReadAllText($TestPlaces) | ConvertFrom-Json }
    $maxis = @(); $steam = @(); $eaApp = @()
    foreach ($key in 'HKLM:\SOFTWARE\Maxis\The Sims 4', 'HKLM:\SOFTWARE\WOW6432Node\Maxis\The Sims 4') {
        $p = Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue
        if ($p -and $p.PSObject.Properties['Install Dir']) { $maxis += $p.'Install Dir' }
    }
    foreach ($pair in @('HKCU:\Software\Valve\Steam', 'SteamPath'), @('HKLM:\SOFTWARE\WOW6432Node\Valve\Steam', 'InstallPath')) {
        $p = Get-ItemProperty -LiteralPath $pair[0] -ErrorAction SilentlyContinue
        if ($p -and $p.PSObject.Properties[$pair[1]]) { $steam += $p.($pair[1]) }
    }
    foreach ($base in $env:ProgramFiles, ${env:ProgramFiles(x86)}) {
        if ($base) { $eaApp += (Join-Path $base 'EA Games\The Sims 4'), (Join-Path $base 'Origin Games\The Sims 4') }
    }
    return New-Object PSObject -Property @{ registry = $maxis; steam = $steam; folders = $eaApp; documents = [Environment]::GetFolderPath('MyDocuments') }
}

function Test-Game([string]$Path) { return $Path -and [IO.File]::Exists([IO.Path]::Combine($Path, 'Game', 'Bin', 'TS4_x64.exe')) }

function Find-Game($Places) {
    if ($Game) {
        $p = [IO.Path]::GetFullPath($Game).TrimEnd('\')
        foreach ($up in $p, [IO.Path]::GetFullPath("$p\.."), [IO.Path]::GetFullPath("$p\..\..")) { if (Test-Game $up) { return $up.TrimEnd('\') } }
        Stop-Here "No Game\Bin\TS4_x64.exe in $Game"
    }
    $all = @($Places.registry)
    foreach ($s in @($Places.steam)) {
        $libs = @($s)
        $vdf = [IO.Path]::Combine($s, 'steamapps', 'libraryfolders.vdf')
        if ([IO.File]::Exists($vdf)) {
            foreach ($m in [regex]::Matches([IO.File]::ReadAllText($vdf), '(?m)^\s*"path"\s+"([^"]+)"')) { $libs += $m.Groups[1].Value -replace '\\\\', '\' }
        }
        foreach ($lib in $libs) {
            $folder = 'The Sims 4'
            $acf = [IO.Path]::Combine($lib, 'steamapps', 'appmanifest_1222670.acf')
            if ([IO.File]::Exists($acf)) { $m = [regex]::Match([IO.File]::ReadAllText($acf), '"installdir"\s+"([^"]+)"'); if ($m.Success) { $folder = $m.Groups[1].Value } }
            $all += [IO.Path]::Combine($lib, 'steamapps', 'common', $folder)
        }
    }
    $all += @($Places.folders)
    $found = @()
    foreach ($p in $all) {
        if (-not (Test-Game $p)) { continue }
        $full = [IO.Path]::GetFullPath($p).TrimEnd('\')
        if (@($found | Where-Object { $_ -eq $full }).Count -eq 0) { $found += $full }
    }
    if ($found.Count -eq 0) { Stop-Here 'The Sims 4 was not found. Start again with -Game "<folder of the game>".' }
    if ($found.Count -gt 1) { Stop-Here ("Several copies of the game were found. Choose one with -Game:`n  " + ($found -join "`n  ")) }
    return $found[0]
}

function Find-UserFolder($Places) {
    if ($UserFolder) {
        $p = [IO.Path]::GetFullPath($UserFolder).TrimEnd('\')
        if (-not [IO.File]::Exists((Join-Path $p 'Options.ini'))) { Stop-Here "No Options.ini in $UserFolder" }
        return $p
    }
    # The folder name follows the language of the game: The / Los / Les / Die / De Sims 4.
    $found = @(); $ea = Join-Path $Places.documents 'Electronic Arts'
    if ([IO.Directory]::Exists($ea)) {
        foreach ($d in [IO.Directory]::GetDirectories($ea)) {
            if ((Split-Path $d -Leaf) -match 'Sims.*4$|4.*Sims$' -and [IO.File]::Exists((Join-Path $d 'Options.ini'))) { $found += $d }
        }
    }
    if ($found.Count -eq 0) { Stop-Here "No The Sims 4 folder with Options.ini in $ea. Start the game once, or use -UserFolder `"<folder>`"." }
    if ($found.Count -gt 1) { Stop-Here ("Several Sims 4 folders were found in Documents. Choose one with -UserFolder:`n  " + ($found -join "`n  ")) }
    return $found[0]
}

function Assert-NotRunning([string]$GamePath) {
    foreach ($p in @(Get-Process -Name 'TS4_x64', 'TS4_DX9_x64', 'TS4_Launcher_x64' -ErrorAction SilentlyContinue)) {
        $path = $null; try { $path = $p.Path } catch { }
        if (-not $path -or $path.StartsWith($GamePath + '\', [StringComparison]::OrdinalIgnoreCase)) { Stop-Here "The Sims 4 is running ($($p.ProcessName)). Close it first. Nothing was changed." }
    }
}

function Assert-Writable([string]$Folder) {
    $probe = Join-Path $Folder ('garden-rt-' + [Guid]::NewGuid().ToString('N') + '.tmp')
    try { [IO.File]::WriteAllText($probe, ''); [IO.File]::Delete($probe) }
    catch { Stop-Here "No permission to write to $Folder. Give your account write access to this folder and try again. Nothing was changed." }
}

# ---- parts the player brings ----

function Get-SetupDll([string]$Setup) {
    # The ReShade setup is a program with a zip behind it. It is only read, never started.
    Add-Type -AssemblyName System.IO.Compression
    $b = [IO.File]::ReadAllBytes($Setup)
    $end = -1
    for ($i = $b.Length - 22; $i -ge [Math]::Max(0, $b.Length - 70000); $i--) { if ($b[$i] -eq 0x50 -and $b[$i + 1] -eq 0x4B -and $b[$i + 2] -eq 5 -and $b[$i + 3] -eq 6) { $end = $i; break } }
    if ($end -lt 0) { return $null }
    $start = $end - [BitConverter]::ToUInt32($b, $end + 12) - [BitConverter]::ToUInt32($b, $end + 16)
    if ($start -lt 0) { return $null }
    $zip = New-Object IO.Compression.ZipArchive (New-Object IO.MemoryStream $b, ([int]$start), ([int]($end + 22 - $start)))
    try {
        $entry = $zip.GetEntry('ReShade64.dll'); if (-not $entry) { return $null }
        $out = New-Object IO.MemoryStream; $in = $entry.Open(); $in.CopyTo($out); $in.Dispose()
        return ,$out.ToArray()
    } finally { $zip.Dispose() }
}

function Find-Beside([string[]]$Masks) {
    foreach ($m in $Masks) { foreach ($f in @([IO.Directory]::GetFiles($root, $m) | Sort-Object -Descending)) { return $f } }
    return ''
}

# Kept in downloads\ beside this script, so that a second installation needs no network. In $Work if that folder is read-only.
function Get-Download($What, [string]$Name, [string]$Help, [string]$Work) {
    $dir = Join-Path $root 'downloads'; $to = Join-Path $dir $Name
    if ([IO.File]::Exists($to)) { if ((Hash $to) -eq $What.sha256) { return $to }; Remove-File $to }
    Say "Download  $($What.url)"
    try { [void][IO.Directory]::CreateDirectory($dir); [IO.File]::WriteAllText("$to.part", '') } catch { $to = Join-Path $Work "download-$Name" }
    # Not Invoke-WebRequest: it cannot save into a folder with [1] in its name.
    try { $web = New-Object Net.WebClient; try { if ($web.Proxy) { $web.Proxy.Credentials = [Net.CredentialCache]::DefaultCredentials }; $web.DownloadFile($What.url, "$to.part") } finally { $web.Dispose() } }
    catch { if ([IO.File]::Exists("$to.part")) { [IO.File]::Delete("$to.part") }; Stop-Here "The download failed: $($_.Exception.GetBaseException().Message)`n$Help Nothing was changed." }
    if ((Hash "$to.part") -ne $What.sha256) { [IO.File]::Delete("$to.part"); Stop-Here "The server sent another file than expected.`n$Help Nothing was changed." }
    [IO.File]::Move("$to.part", $to)
    return $to
}

function Get-ReShadeDll([string]$Work) {
    $src = $ReShade; if (-not $src) { $src = Find-Beside 'ReShade_Setup_*_Addon.exe', 'ReShade64.dll' }
    if (-not $src) { $src = Get-Download $Manifest.downloads.reshade 'ReShade_Setup_6.9.1_Addon.exe' 'Download "ReShade 6.9.1 with full add-on support" from https://reshade.me and put ReShade_Setup_6.9.1_Addon.exe next to INSTALL.cmd. Do not run it.' $Work }
    if (-not [IO.File]::Exists($src)) { Stop-Here "Not found: $src" }
    $dll = Join-Path $Work 'dxgi.dll'
    if ([IO.Path]::GetExtension($src) -eq '.exe') {
        $data = Get-SetupDll $src
        if ($null -eq $data) { Stop-Here "$(Split-Path $src -Leaf) is not a ReShade setup." }
        [IO.File]::WriteAllBytes($dll, $data)
    } else { [IO.File]::Copy($src, $dll) }
    if ((Hash $dll) -ne $Known) {
        if (-not (Is-ReShade $dll)) { Stop-Here "$(Split-Path $src -Leaf) is not ReShade." }
        if (Is-Signed $dll) { Stop-Here 'This is ReShade without full add-on support. Take the download "with full add-on support".' }
        if ((Version-Of $dll) -lt $MinReShade) { Stop-Here "ReShade $(Version-Of $dll) is too old. Version 6.9.1 is needed." }
        Warn "ReShade $(Version-Of $dll) was not tested. Tested: 6.9.1."
    }
    return $dll
}

function Get-DlssDll([string]$Work) {
    $src = $Dlss; if (-not $src) { $src = Find-Beside 'nvngx_dlss.dll' }
    if (-not $src) { $src = Get-Download $Manifest.downloads.dlss 'nvngx_dlss.dll' 'Download nvngx_dlss.dll from https://github.com/NVIDIA/DLSS/blob/v310.9.16/lib/Windows_x86_64/rel/nvngx_dlss.dll and put it next to INSTALL.cmd.' $Work }
    if (-not [IO.File]::Exists($src)) { Stop-Here "Not found: $src" }
    $dll = Join-Path $Work 'nvngx_dlss.dll'; [IO.File]::Copy($src, $dll)
    if ((Hash $dll) -ne $KnownDlss) {
        $sign = Get-AuthenticodeSignature -LiteralPath $dll
        if ($sign.Status -ne 'Valid' -or $sign.SignerCertificate.Subject -notmatch 'O=NVIDIA Corporation') { Stop-Here 'nvngx_dlss.dll has no valid NVIDIA signature.' }
        if ((Version-Of $dll) -lt [version]'310.0') { Stop-Here "DLSS $(Version-Of $dll) is too old. Version 310.9.16 is needed." }
        Warn "DLSS $(Version-Of $dll) was not tested. Tested: 310.9.16."
    }
    return $dll
}

# ---- checks ----

function Test-Version([string]$GamePath) {
    $s = $Manifest.game
    $exe = [Diagnostics.FileVersionInfo]::GetVersionInfo([IO.Path]::Combine($GamePath, 'Game', 'Bin', 'TS4_x64.exe')).FileVersion
    if (-not $exe) { $exe = 'unknown' }
    $build = ''
    $acf = [IO.Path]::GetFullPath([IO.Path]::Combine($GamePath, '..', '..', 'appmanifest_1222670.acf'))
    if ([IO.File]::Exists($acf)) { $m = [regex]::Match([IO.File]::ReadAllText($acf), '"buildid"\s+"(\d+)"'); if ($m.Success) { $build = $m.Groups[1].Value } }
    $line = "Game version $exe"; if ($build) { $line += ", Steam build $build" }
    Say $line
    if ($exe -ne $s.exe -or ($build -and $build -ne $s.steam)) {
        Warn "Garden RT was only tested with $($s.exe) (Steam build $($s.steam)). In another version ray tracing can stay off or draw wrong."
    }
}

function Test-Computer {
    if ($TestPlaces) { return }
    Demand ([Environment]::OSVersion.Version.Build -ge 19041) 'Windows 10 version 2004 or newer is needed for DirectX Raytracing 1.1.'
    $cards = @(); try { $cards = @(Get-CimInstance Win32_VideoController | ForEach-Object { $_.Name }) } catch { }
    if ($cards.Count) {
        Demand (@($cards | Where-Object { $_ -match 'RTX' }).Count -gt 0) "No NVIDIA RTX card found ($($cards -join ', ')). Without DLSS there is no ray tracing and the picture loses its anti-aliasing."
        if ($cards.Count -gt 1) { Say 'More than one graphics adapter. If ray tracing stays off, set TS4_x64.exe to "High performance" in Windows Settings, System, Display, Graphics.' }
    }
}

function Test-Options([string]$UserFolderPath) {
    $text = [IO.File]::ReadAllText((Join-Path $UserFolderPath 'Options.ini'))
    if ($text -match '(?m)^\s*modsdisabled\s*=\s*1' -or $text -notmatch '(?m)^\s*scriptmodsenabled\s*=\s*1') {
        Warn 'Mods are switched off in the game. In Game Options, Other, tick "Enable Custom Content and Mods" and "Script Mods Allowed", then restart the game. Without script mods lamps, candles and windows cast no traced light.'
    }
    if ($text -match '(?m)^\s*forcedx9\s*=\s*1') { Warn 'The game is set to DirectX 9. Garden RT works only with DirectX 11.' }
}

function Test-Conflicts([string]$UserFolderPath) {
    $ours = @{}; $s = Get-GardenSettings
    foreach ($t in $s.tables) { $ours[[Convert]::ToUInt32($t.group, 16)] = 1 }
    $ours[[Convert]::ToUInt32($s.interior.group, 16)] = 1
    $mods = Join-Path $UserFolderPath 'Mods'
    try { $all = [IO.Directory]::GetFiles($mods, '*.package', 'AllDirectories') }
    catch { Warn "Mods could not be searched for lighting mods: $($_.Exception.GetBaseException().Message)"; return }
    foreach ($f in $all) {
        if ($f.StartsWith((Join-Path $mods 'Garden\'), [StringComparison]::OrdinalIgnoreCase)) { continue }
        try { $hit = @([GardenTables]::Settings($f) | Where-Object { $ours.ContainsKey($_) }) } catch { continue }
        if ($hit.Count) { Warn "$($f.Substring($mods.Length + 1)) changes the same light settings. Only one of the two will work, take one out." }
    }
}

# ---- changing files ----

function Save-State($State) {
    $bytes = $Utf8.GetBytes((ConvertTo-Json $State -Depth 6))
    foreach ($to in $StateFiles) {
        $tmp = "$to.new"
        $f = New-Object IO.FileStream $tmp, 'Create'
        try { $f.Write($bytes, 0, $bytes.Length); $f.Flush($true) } finally { $f.Dispose() }
        if ([IO.File]::Exists($to)) { Invoke-Patient { [IO.File]::Replace($tmp, $to, [NullString]::Value) } } else { Invoke-Patient { [IO.File]::Move($tmp, $to) } }
    }
}
function Put-File([string]$From, [string]$To) {
    $was = $null
    if ([IO.File]::Exists($To)) { $was = [IO.File]::GetAttributes($To); [IO.File]::SetAttributes($To, 'Normal') }
    try { Invoke-Patient { [IO.File]::Copy($From, $To, $true) } } catch { if ($null -ne $was) { [IO.File]::SetAttributes($To, $was) }; throw }
}
# Called when every file is back, so a copy that is still open somewhere is no failure.
function Remove-StateDir {
    foreach ($f in $StateFiles) { Remove-File $f }
    try {
        foreach ($f in [IO.Directory]::GetFiles($StateDir, '*', 'AllDirectories')) { [IO.File]::SetAttributes($f, 'Normal') }
        Invoke-Patient { [IO.Directory]::Delete($StateDir, $true) }
    } catch { Warn "Another program holds a file in $StateDir. The folder is no longer needed, delete it later." }
}
function Get-Aside { return "$StateDir-kept-" + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') }
function Remove-File([string]$Path) { if ([IO.File]::Exists($Path)) { [IO.File]::SetAttributes($Path, 'Normal'); Invoke-Patient { [IO.File]::Delete($Path) } } }

function Get-Logs([string]$GamePath, [string]$UserFolderPath, [bool]$OwnReShade) {
    $bin = [IO.Path]::Combine($GamePath, 'Game', 'Bin'); $list = @(); $own = [IO.Path]::Combine($bin, 'GardenRT', 'logs')
    foreach ($d in $own, $SpareLogs) { if ([IO.Directory]::Exists($d)) { $list += [IO.Directory]::GetFiles($d) } }
    if ($OwnReShade -and [IO.Directory]::Exists($bin)) { $list += [IO.Directory]::GetFiles($bin, 'ReShade.log*') }
    $lamp = [IO.Path]::Combine($UserFolderPath, 'Mods', 'GardenLamps', 'garden-lamps.log')
    if ([IO.File]::Exists($lamp)) { $list += $lamp }
    return ,@($list)
}

# Puts back every file this installer changed. Files somebody else changed since are left alone.
# Without -Gone the game folder is there. With it only the Sims 4 folder in Documents is put back.
function Undo($State, [switch]$Gone) {
    $kept = @()
    $files = @($State.files)
    $bin = [IO.Path]::Combine($State.game, 'Game', 'Bin')
    # A ReShade the player updated stays, and its settings stay with it.
    $dxgi = @($files | Where-Object { $_.path -eq [IO.Path]::Combine($bin, 'dxgi.dll') })
    $updated = $false
    if ($State.complete -and $dxgi.Count) { $h = Hash $dxgi[0].path; $updated = $null -ne $h -and $h -ne $dxgi[0].new -and $h -ne $dxgi[0].old -and (Is-ReShade $dxgi[0].path) }
    for ($i = $files.Count - 1; $i -ge 0; $i--) {
        $f = $files[$i]
        if ($Gone -and $f.path.StartsWith($State.game + '\', [StringComparison]::OrdinalIgnoreCase)) { continue }
        $now = Hash $f.path
        $original = if ($f.backup) { Join-Path $StateDir $f.backup } else { $null }
        if ($original -and (Hash $original) -ne $f.old) { Stop-Here "The backup of $($f.path) is damaged. Nothing more was changed. Backups: $StateDir" }
        if ($now -eq $f.old) { continue }
        # The Sims 4 folder in Documents was deleted: there is no place to put the earlier file.
        if ($null -eq $now -and $f.path.StartsWith($State.profile + '\', [StringComparison]::OrdinalIgnoreCase) -and -not [IO.Directory]::Exists($State.profile)) { $kept += $f; continue }
        $foreign = $null -ne $now -and $now -ne $f.new -and -not $f.mutable -and $State.complete
        if ($updated -and $null -ne $now -and (Split-Path $f.path -Leaf) -in 'ReShade.ini', 'ReShadePreset.ini') { $foreign = $true }
        if ($foreign) { $kept += $f; continue }
        if ($original) {
            [void][IO.Directory]::CreateDirectory((Split-Path $f.path -Parent))
            Put-File $original $f.path
            [IO.File]::SetAttributes($f.path, [IO.FileAttributes][int]$f.attributes)
        } else { Remove-File $f.path }
    }
    $had = @($State.logs)
    foreach ($log in (Get-Logs $State.game $State.profile $State.ownReShade)) { if ($had -notcontains $log) { Remove-File $log } }
    $dirs = @($SpareLogs) + @($State.dirs)
    for ($i = $dirs.Count - 1; $i -ge 0; $i--) {
        if ([IO.Directory]::Exists($dirs[$i]) -and [IO.Directory]::GetFileSystemEntries($dirs[$i]).Count -eq 0) { [IO.Directory]::Delete($dirs[$i]) }
    }
    return ,$kept
}

function Read-State {
    $there = @($StateFiles | Where-Object { [IO.File]::Exists($_) })
    if (-not $there.Count) { return $null }
    foreach ($f in $there) {
        try { $s = [IO.File]::ReadAllText($f) | ConvertFrom-Json } catch { continue }
        if ($s -and $s.PSObject.Properties['files'] -and $s.PSObject.Properties['complete']) { return $s }
    }
    Stop-Here "The list of installed files is damaged: $StateFile. The copies of your earlier files are in $StateDir\backup. Nothing was changed."
}

# A folder was moved, with the game or with Documents: the same file of ours lies in the new place, so the list follows it.
function Follow-Folder($State, [string]$Key, [string]$New, [string]$Proof) {
    $old = $State.$Key
    if (-not $New -or $old -eq $New) { return $false }
    $move = { param($p) if ($p.StartsWith($old + '\', [StringComparison]::OrdinalIgnoreCase)) { $New + $p.Substring($old.Length) } else { $p } }
    $row = @($State.files | Where-Object { (Split-Path $_.path -Leaf) -eq $Proof })
    if (-not $row.Count -or (Hash (& $move $row[0].path)) -ne $row[0].new) { return $false }
    foreach ($f in $State.files) { $f.path = & $move $f.path }
    $State.dirs = @($State.dirs | ForEach-Object { & $move $_ }); $State.logs = @($State.logs | ForEach-Object { & $move $_ })
    $State.$Key = $New; Save-State $State
    Say "Moved     $old -> $New"
    return $true
}
function Test-Profile([string]$Path) { return [IO.File]::Exists([IO.Path]::Combine($Path, 'Options.ini')) }
function Follow-Moves($State) {
    if (-not (Test-Game $State.game)) {
        $new = ''; try { $new = Find-Game (Get-Places) } catch { if ($Game) { throw } }
        [void](Follow-Folder $State 'game' $new 'garden-rt.addon64')
    }
    if (-not (Test-Profile $State.profile)) {
        $new = ''; try { $new = Find-UserFolder (Get-Places) } catch { if ($UserFolder) { throw } }
        if (-not $new -and -not $Force) { Stop-Here "The Sims 4 folder in Documents is gone: $($State.profile). Start again with -UserFolder `"<new folder>`" if it was moved, or with -Force if it was deleted. Nothing was changed." }
        if ($new) { [void](Follow-Folder $State 'profile' $new 'GardenLamps.ts4script') }
    }
}

# Removal without the game folder, for example on a drive that was not connected, sets the list aside.
# When the game is back with the add-on in it, the list is valid again.
function Restore-State {
    $parent = Split-Path $StateDir -Parent
    if ([IO.Directory]::Exists($StateDir) -or -not [IO.Directory]::Exists($parent)) { return }
    foreach ($d in @([IO.Directory]::GetDirectories($parent, (Split-Path $StateDir -Leaf) + '-kept-*') | Sort-Object -Descending)) {
        try { $s = [IO.File]::ReadAllText([IO.Path]::Combine($d, 'install.json')) | ConvertFrom-Json; $row = @($s.files | Where-Object { (Split-Path $_.path -Leaf) -eq 'garden-rt.addon64' }) } catch { continue }
        if ($row.Count -and (Hash $row[0].path) -eq $row[0].new) { Invoke-Patient { [IO.Directory]::Move($d, $StateDir) }; Say 'The game folder is back, its list of installed files is used again.'; return }
    }
}

function Uninstall-Garden([switch]$Quiet) {
    if (-not $Quiet) { Restore-State }
    $state = Read-State
    if ($null -eq $state) {
        $left = ''; try { $left = [IO.Path]::Combine((Find-Game (Get-Places)), 'Game', 'Bin', 'garden-rt.addon64') } catch { }
        if ($left -and [IO.File]::Exists($left)) { Stop-Here "The list of installed files is missing, but the add-on is there: $left. Run INSTALL.cmd once, then UNINSTALL.cmd. Nothing was changed." }
        Say 'Garden RT is not installed.'; return
    }
    Follow-Moves $state
    if (-not (Test-Game $state.game)) {
        # Deleted, or on a drive that is not connected. The copies are kept for the second case.
        Assert-NotRunning $state.game; if ([IO.Directory]::Exists($state.profile)) { Assert-Writable $state.profile }
        $kept = Undo $state -Gone
        $aside = Get-Aside; Invoke-Patient { [IO.Directory]::Move($StateDir, $aside) }
        Warn "The game folder is gone: $($state.game). Only the Sims 4 folder in Documents was put back. If the game comes back, run UNINSTALL.cmd again. The list and copies of the earlier files are in $aside"
        foreach ($f in $kept) { Say "  changed later, left as it is: $($f.path)" }
        return
    }
    Assert-NotRunning $state.game
    Assert-Writable ([IO.Path]::Combine($state.game, 'Game', 'Bin'))
    if (-not $Quiet) {
        foreach ($f in $state.files) {
            if ((Split-Path $f.path -Leaf) -ne 'ReShadePreset.ini') { continue }
            $h = Hash $f.path
            if ($h -and $h -ne $f.new -and $h -ne $f.old) { $copy = (Get-Aside) + '-ReShadePreset.ini'; [IO.File]::Copy($f.path, $copy); Say "Your ReShade preset was changed after the installation. A copy is kept: $copy" }
        }
    }
    $kept = Undo $state
    if ($kept.Count) {
        $aside = Get-Aside
        Invoke-Patient { [IO.Directory]::Move($StateDir, $aside) }
        Warn "These files were changed by something else after the installation and were left as they are. Your earlier versions are in $aside"
        foreach ($f in $kept) { Say "  $($f.path)  $(if ($f.backup) { "earlier version: $($f.backup)" } else { 'did not exist before' })" }
    } else { Remove-StateDir }
    if (-not $Quiet) { Say 'Garden RT is removed. The files it replaced are back.' }
}

function Test-Payload {
    foreach ($p in $Manifest.payload.PSObject.Properties) {
        $h = Hash (Join-Path $root $p.Name)
        if ($null -eq $h) { Stop-Here "$($p.Name) is missing. Extract the whole zip again. An antivirus program may have removed the file. Nothing was changed." }
        if ($h -ne $p.Value) { Stop-Here "$($p.Name) is not the file of this release. Extract the zip again. Nothing was changed." }
    }
}

function Set-IniMode([string]$From, [string]$To, [string]$Name) {
    $text = [IO.File]::ReadAllText($From)
    if ($text -match '(?m)^[^\S\n]*Mode[^\S\n]*=') { $text = [regex]::Replace($text, '(?m)^([^\S\n]*Mode[^\S\n]*=[^\S\n]*)[^\s;]*', ('${1}' + $Name)) }
    elseif ($text -match '(?m)^\s*\[GardenRT\]') { $text = [regex]::Replace($text, '(?m)^\s*\[GardenRT\][^\n]*(\n|$)', "[GardenRT]`r`nMode=$Name`r`n") }
    else { $text = "[GardenRT]`r`nMode=$Name`r`n$text" }
    [IO.File]::WriteAllText($To, $text)
}

# The mode is both a key of garden-rt.ini and the scene size in GraphicsRules.sgr.
function Switch-Mode {
    if (-not $Mode) { Stop-Here 'Name the mode: DLAA, Quality or Balanced.' }
    $state = Read-State
    if ($null -eq $state) { Stop-Here 'Garden RT is not installed.' }
    if (-not $state.complete) { Stop-Here 'The last installation did not finish. Run INSTALL.cmd again. Nothing was changed.' }
    Follow-Moves $state
    Assert-NotRunning $state.game
    $rules = [IO.Path]::Combine($state.profile, 'ConfigOverride', 'GraphicsRules.sgr')
    $ini = [IO.Path]::Combine($state.game, 'Game', 'Bin', 'GardenRT', 'garden-rt.ini')
    $row = @($state.files | Where-Object { $_.path -eq $rules }) | Select-Object -First 1
    if (-not $row -or (Hash $rules) -ne $row.new) { Stop-Here "$rules was changed by something else. Run INSTALL.cmd to write it again. Nothing was changed." }
    if (-not [IO.File]::Exists($ini)) { Stop-Here "$ini is missing. Run INSTALL.cmd again. Nothing was changed." }
    $work = Join-Path $StateDir 'mode'; [void][IO.Directory]::CreateDirectory($work)
    try {
        New-GardenRules $state.game (Join-Path $work 'new.sgr') $Mode; Set-IniMode $ini (Join-Path $work 'new.ini') $Mode
        [IO.File]::Copy($rules, (Join-Path $work 'old.sgr'), $true)
        # A run that is killed in between leaves a file the record does not know. INSTALL.cmd writes it again.
        Put-File (Join-Path $work 'new.sgr') $rules
        try { Put-File (Join-Path $work 'new.ini') $ini } catch { Put-File (Join-Path $work 'old.sgr') $rules; throw }
        $row.new = Hash $rules; $state.mode = $Mode; Save-State $state
    } finally { Invoke-Patient { [IO.Directory]::Delete($work, $true) } }
    Say "Mode $Mode. It is active from the next start of the game."
}

# ---- a zip for a problem report ----

function Hide-Names([string]$Text) {
    $folder = if ($env:USERPROFILE) { Split-Path $env:USERPROFILE -Leaf } else { '' } # differs after an account was renamed
    foreach ($pair in @($folder, 'USER'), @($env:USERNAME, 'USER'), @($env:COMPUTERNAME, 'PC')) {
        if (-not $pair[0]) { continue }
        $name = [regex]::Escape($pair[0])
        $Text = [regex]::Replace($Text, "(?i)(\\|/)$name(?=\\|/|\s|`"|'|$)", ('${1}<' + $pair[1] + '>'))
        if ($pair[0].Length -ge 4) { $Text = [regex]::Replace($Text, "(?i)(?<![A-Za-z0-9])$name(?![A-Za-z0-9])", ('<' + $pair[1] + '>')) }
    }
    return $Text
}

function New-Report {
    $lines = New-Object Collections.Generic.List[string]
    $try = { param([string]$Title, [scriptblock]$What)
        $lines.Add(''); $lines.Add("== $Title")
        try { foreach ($l in @(& $What)) { $lines.Add("$l") } } catch { $lines.Add("not available: $($_.Exception.GetBaseException().Message)") } }
    $state = $null; $stateError = ''
    try { $state = Read-State } catch { $stateError = $_.Exception.Message }
    $gamePath = ''; $profilePath = ''
    if ($state) { $gamePath = $state.game; $profilePath = $state.profile }
    else {
        $places = Get-Places
        try { $gamePath = Find-Game $places } catch { $lines.Add($_.Exception.Message) }
        try { $profilePath = Find-UserFolder $places } catch { $lines.Add($_.Exception.Message) }
    }
    $lines.Insert(0, "Garden RT $($Manifest.version), problem report, $(Get-Date -Format 'yyyy-MM-dd HH:mm')")
    & $try 'Installation' {
        if ($stateError) { return $stateError }
        if (-not $state) { return 'not installed' }
        "release $($state.release), mode $($state.mode), installed $($state.date), complete $($state.complete), own ReShade $($state.ownReShade)"
        Get-FileStates $state
    }
    & $try 'Game' {
        "folder $gamePath"
        "version $([Diagnostics.FileVersionInfo]::GetVersionInfo([IO.Path]::Combine($gamePath, 'Game', 'Bin', 'TS4_x64.exe')).FileVersion), made for $($Manifest.game.exe)"
        $acf = [IO.Path]::GetFullPath([IO.Path]::Combine($gamePath, '..', '..', 'appmanifest_1222670.acf'))
        if ([IO.File]::Exists($acf)) { $m = [regex]::Match([IO.File]::ReadAllText($acf), '"buildid"\s+"(\d+)"'); "Steam build $($m.Groups[1].Value)" } else { 'not a Steam copy' }
        "GraphicsRules.sgr $(Hash ([IO.Path]::Combine($gamePath, 'Game', 'Bin', 'GraphicsRules.sgr')))"
    }
    & $try 'Libraries in Game\Bin' {
        foreach ($f in [IO.Directory]::GetFiles([IO.Path]::Combine($gamePath, 'Game', 'Bin')) | Sort-Object) {
            if ($f -notmatch '\.(dll|asi|addon|addon32|addon64)$') { continue }
            $v = [Diagnostics.FileVersionInfo]::GetVersionInfo($f)
            '{0}  {1}  {2}  {3}' -f (Split-Path $f -Leaf), $v.FileVersion, $v.ProductName, (Hash $f).Substring(0, 16)
        }
    }
    & $try 'Options' {
        [IO.File]::ReadAllLines(([IO.Path]::Combine($profilePath, 'Options.ini'))) | Where-Object { $_ -match '^\s*(forcedx9|modsdisabled|scriptmodsenabled|fullscreen|windowedfullscreen|resolution\w*|screenwidth|screenheight|refreshrate|verticalsync|frameratelimit|edgesmoothing|postprocessing|simquality|objectquality|lightingquality|terrainquality|generalreflections|visualeffects|viewdistance|uncompressedtextures|laptopmode)\s*=' }
        "Mods folder: $(@([IO.Directory]::GetFiles((Join-Path $profilePath 'Mods'), '*.package', 'AllDirectories')).Count) packages, $(@([IO.Directory]::GetFiles((Join-Path $profilePath 'Mods'), '*.ts4script', 'AllDirectories')).Count) scripts"
        $over = Join-Path $profilePath 'ConfigOverride'
        "ConfigOverride: $(if ([IO.Directory]::Exists($over)) { @([IO.Directory]::GetFiles($over) | ForEach-Object { Split-Path $_ -Leaf }) -join ', ' } else { 'none' })"
    }
    & $try 'Computer' {
        $os = Get-CimInstance Win32_OperatingSystem; "$($os.Caption) $($os.Version), $([Math]::Round($os.TotalVisibleMemorySize / 1MB)) GB"
        foreach ($c in Get-CimInstance Win32_Processor) { $c.Name.Trim() }
        foreach ($c in Get-CimInstance Win32_VideoController) { "$($c.Name), driver $($c.DriverVersion), $($c.CurrentHorizontalResolution)x$($c.CurrentVerticalResolution) @ $($c.CurrentRefreshRate)" }
    }
    & $try 'Crashes of the game in the Windows event log, last 30 days' {
        $found = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'Application Error', 'Application Hang'; StartTime = (Get-Date).AddDays(-30) } -ErrorAction SilentlyContinue | Where-Object { $_.Message -match 'TS4_' } | Select-Object -First 10)
        if (-not $found.Count) { return 'none' }
        foreach ($e in $found) { "$($e.TimeCreated.ToString('yyyy-MM-dd HH:mm:ss')) $($e.Message -replace '\s*\r?\n\s*', ' | ')" }
    }

    $copy = @()
    if ($gamePath) {
        $bin = [IO.Path]::Combine($gamePath, 'Game', 'Bin'); $own = [IO.Path]::Combine($bin, 'GardenRT')
        if ([IO.Directory]::Exists($own)) { $copy += [IO.Directory]::GetFiles($own, '*.ini') }
        if ([IO.Directory]::Exists("$own\logs")) { $copy += [IO.Directory]::GetFiles("$own\logs") }
        $copy += "$bin\ReShade.log", "$bin\ReShade.ini"
    }
    if ([IO.Directory]::Exists($SpareLogs)) { $lines.Add("The add-on could not write to the game folder at least once, see spare-*.log"); $copy += [IO.Directory]::GetFiles($SpareLogs) }
    if ($profilePath) {
        $copy += [IO.Path]::Combine($profilePath, 'Mods', 'GardenLamps', 'garden-lamps.log')
        foreach ($m in 'lastException*.txt', 'lastUIException*.txt', 'lastCrash*.txt') { $copy += @($(if ([IO.Directory]::Exists($profilePath)) { [IO.Directory]::GetFiles($profilePath, $m) }) | Sort-Object { [IO.File]::GetLastWriteTime($_) } -Descending | Select-Object -First 2) }
    }
    $dir = $Out; if (-not $dir) { $dir = [Environment]::GetFolderPath('Desktop') }
    if (-not $dir -or -not [IO.Directory]::Exists($dir)) { $dir = $root }
    $zipPath = Join-Path ([IO.Path]::GetFullPath($dir)) "GardenRT-report-$(Get-Date -Format 'yyyyMMdd-HHmmss').zip"
    Add-Type -AssemblyName System.IO.Compression
    $zip = New-Object IO.Compression.ZipArchive (New-Object IO.FileStream $zipPath, 'CreateNew'), 'Create'
    $put = { param([string]$Name, [string]$Text) $s = $zip.CreateEntry($Name).Open(); try { $b = $Utf8.GetBytes((Hide-Names $Text)); $s.Write($b, 0, $b.Length) } finally { $s.Dispose() } }
    try {
        foreach ($f in $copy) {
            if (-not [IO.File]::Exists($f)) { continue }
            try {
                # The game may be running and hold its logs open. The end of a long file matters most.
                $s = New-Object IO.FileStream $f, 'Open', 'Read', 'ReadWrite, Delete'
                try { $max = 8MB; if ($s.Length -gt $max) { [void]$s.Seek(-$max, 'End') }; $text = (New-Object IO.StreamReader $s).ReadToEnd() } finally { $s.Dispose() }
                & $put "$(if ($f.StartsWith($SpareLogs)) { 'spare-' })$(Split-Path $f -Leaf)" $text
            } catch { $lines.Add("could not read $(Split-Path $f -Leaf): $($_.Exception.GetBaseException().Message)") }
        }
        & $put 'report.txt' (($lines -join "`r`n") + "`r`n")
    } finally { $zip.Dispose() }
    Say "Report    $zipPath"
    Say 'It holds logs, file lists and the data of this PC, no saves and no pictures. Your Windows name is replaced. Look through it before you attach it to an issue.'
}

function Get-FileStates($State) {
    foreach ($f in $State.files) { $h = Hash $f.path; '  {0,-8} {1}' -f $(if ($h -eq $f.new) { 'ok' } elseif ($null -eq $h) { 'missing' } elseif ($f.mutable) { 'edited' } else { 'changed' }), $f.path }
}

function Install-Garden {
    $places = Get-Places
    $gamePath = Find-Game $places; $profilePath = Find-UserFolder $places
    Say "Game      $gamePath"; Say "Profile   $profilePath"
    $bin = [IO.Path]::Combine($gamePath, 'Game', 'Bin'); $mods = Join-Path $profilePath 'Mods'; $over = Join-Path $profilePath 'ConfigOverride'
    if (-not [IO.Directory]::Exists($mods)) { Stop-Here "No Mods folder in $profilePath. Start the game once, close it and try again." }
    Assert-NotRunning $gamePath
    Restore-State
    $previous = Read-State
    if ($previous) {
        if (-not (Test-Game $previous.game)) { [void](Follow-Folder $previous 'game' $gamePath 'garden-rt.addon64') }
        if (-not (Test-Profile $previous.profile)) { [void](Follow-Folder $previous 'profile' $profilePath 'GardenLamps.ts4script') }
        if ($previous.game -ne $gamePath -or $previous.profile -ne $profilePath) { Stop-Here "Garden RT is installed for $($previous.game) and $($previous.profile). Run UNINSTALL.cmd first." }
    }
    # The add-on without a list: the list was deleted. Our own files must not count as earlier files of the player.
    $orphan = -not $previous -and [IO.File]::Exists((Join-Path $bin 'garden-rt.addon64'))
    if ($orphan) { Warn 'The list of installed files is missing. What Garden RT left behind is taken over.' }
    Assert-Writable $bin; Assert-Writable $profilePath
    Test-Version $gamePath
    Test-Computer
    $choice = $Mode; $usual = 'DLAA'
    if ($previous) { $usual = $previous.mode }
    if (-not $choice -and $Ask) {
        if ($previous) { Say ''; Say "Installed now: $usual" }
        Say ''; Say '1  DLAA      full resolution, best picture'; Say '2  Quality   2/3 of the resolution, DLSS'; Say '3  Balanced  58 % of the resolution, DLSS'
        $answer = "$(Read-Host "Mode (1-3, Enter = $usual)")"
        $choice = switch ($answer.Trim()) { '' { $usual } '1' { 'DLAA' } '2' { 'Quality' } '3' { 'Balanced' } default { Stop-Here 'No such mode. Nothing was changed.' } }
    }
    if (-not $choice) { $choice = $usual }
    $work = Join-Path ([IO.Path]::GetTempPath()) ('GardenRT-' + [Guid]::NewGuid().ToString('N'))
    [void][IO.Directory]::CreateDirectory($work); $removed = $false
    try {
        # Everything is prepared before the first change, also when an installed version is replaced.
        $files = Join-Path $root 'payload'; Test-Payload
        $plan = New-Object Collections.ArrayList
        $add = { param($from, $to, $mutable) [void]$plan.Add(@{ from = $from; to = $to; mutable = [bool]$mutable }) }
        $rules = Join-Path $work 'GraphicsRules.sgr'; New-GardenRules $gamePath $rules $choice
        & $add $rules (Join-Path $over 'GraphicsRules.sgr')
        & $add (Join-Path $bin 'Ts4CommonRules.sgr') (Join-Path $over 'Ts4CommonRules.sgr')
        foreach ($part in @('GardenLight', { param($o) New-GardenLight $gamePath $o }), @('GardenInterior', { param($o) New-GardenInterior $gamePath $o })) {
            $package = Join-Path $work "$($part[0]).package"
            try { & $part[1] $package; & $add $package ([IO.Path]::Combine($mods, 'Garden', "$($part[0]).package")) }
            catch { Warn "$($part[0]) is left out: $($_.Exception.GetBaseException().Message)" }
        }
        & $add (Join-Path $files 'GardenLamps.ts4script') ([IO.Path]::Combine($mods, 'GardenLamps', 'GardenLamps.ts4script'))
        & $add (Join-Path $files 'garden-rt.addon64') (Join-Path $bin 'garden-rt.addon64')
        $ini = [IO.Path]::Combine($bin, 'GardenRT', 'garden-rt.ini'); $from = Join-Path $files 'garden-rt.ini'
        if (($previous -or $orphan) -and [IO.File]::Exists($ini)) { $from = $ini } # the player's own numbers stay
        $new = Join-Path $work 'garden-rt.ini'; Set-IniMode $from $new $choice
        & $add $new $ini $true
        & $add (Get-DlssDll $work) ([IO.Path]::Combine($bin, 'GardenRT', 'nvngx_dlss.dll'))

        # What dxgi.dll was before Garden RT, also when this run replaces an older version of it.
        $dxgi = Join-Path $bin 'dxgi.dll'; $before = $dxgi
        if ($previous) { foreach ($f in $previous.files) { if ($f.path -eq $dxgi -and (Hash $dxgi) -eq $f.new) { $before = if ($f.backup) { Join-Path $StateDir $f.backup } else { '' } } } }
        if ($orphan -and (Hash $dxgi) -eq $Known -and (Hash (Join-Path $bin 'ReShadePreset.ini')) -eq (Hash (Join-Path $files 'ReShadePreset.ini'))) { $before = '' }
        $orphanReShade = $orphan -and -not $before
        $own = $true
        $d3d = Join-Path $bin 'd3d11.dll'
        if ($before -and -not [IO.File]::Exists($before)) { $before = '' }
        if (-not $before -and [IO.File]::Exists($d3d) -and (Is-ReShade $d3d)) { $before = $d3d }
        if ($before) {
            $name = Split-Path $before -Leaf; if ($previous) { $name = 'dxgi.dll' }
            $problem = ''
            if (-not (Is-ReShade $before)) { $problem = "Another mod already uses $name in Game\Bin." }
            elseif (Is-Signed $before) { $problem = "The installed ReShade has no full add-on support." }
            elseif ((Version-Of $before) -lt $MinReShade) { $problem = "The installed ReShade $(Version-Of $before) is older than 6.9.1." }
            if (-not $problem) { $own = $false; Say "ReShade   $(Version-Of $before) is already there and stays, with its settings." }
            elseif ($before -eq $d3d) { Stop-Here "$problem It is installed as d3d11.dll. Update it with the ReShade setup. Nothing was changed." }
            elseif (-not $ReplaceDxgi) { Stop-Here "$problem Use -ReplaceDxgi to replace it. The old file is kept and UNINSTALL.cmd puts it back. Nothing was changed." }
            else { Warn "$problem It is replaced until Garden RT is removed." }
        }
        if ($own) {
            & $add (Get-ReShadeDll $work) $dxgi
            foreach ($n in 'ReShade.ini', 'ReShadePreset.ini') {
                $from = Join-Path $files $n; $to = Join-Path $bin $n
                # What the player set in our ReShade survives an update.
                if ($previous -and $previous.ownReShade -and [IO.File]::Exists($to) -and @($previous.files | Where-Object { $_.path -eq $to -and $_.new -ne (Hash $to) }).Count) { $from = Join-Path $work $n; [IO.File]::Copy($to, $from) }
                & $add $from $to $true
            }
        } else {
            $ini = Join-Path $bin 'ReShade.ini'
            if ([IO.File]::Exists($ini) -and [IO.File]::ReadAllText($ini) -match '(?m)^\s*AddonPath\s*=\s*(\S.*?)\s*$') {
                $value = $Matches[1]
                $here = @($value -split ',' | Where-Object { try { [IO.Path]::GetFullPath([IO.Path]::Combine($bin, $_.Trim())).TrimEnd('\') -eq $bin } catch { $false } })
                if (-not $here.Count) { Warn "Your ReShade.ini loads add-ons from `"$value`". Copy garden-rt.addon64 there or empty AddonPath." }
            }
        }
        foreach ($p in $plan) { if (-not [IO.File]::Exists($p.from)) { Stop-Here "The package is incomplete: $($p.from)" }; $p.hash = Hash $p.from }
        # The rules come from the live game folder, so take a copy before an older version is removed.
        foreach ($p in $plan) { if ($p.from.StartsWith($bin, [StringComparison]::OrdinalIgnoreCase)) { $c = Join-Path $work (Split-Path $p.from -Leaf); [IO.File]::Copy($p.from, $c); $p.from = $c } }

        Test-Conflicts $profilePath
        if ($previous) { Say 'Replacing the installed version of Garden RT.'; $removed = $true; Uninstall-Garden -Quiet }
        if ([IO.Directory]::Exists($StateDir)) {
            $aside = Get-Aside
            try { Invoke-Patient { [IO.Directory]::Move($StateDir, $aside) } }
            catch { Stop-Here "Another program holds a file in $StateDir. Close it and start INSTALL.cmd again.$(if ($previous) { ' The version installed before was removed.' } else { ' Nothing was changed.' })" }
            Warn "An old folder of the installer was moved to $aside"
        }
        [void][IO.Directory]::CreateDirectory((Join-Path $StateDir 'backup'))
        foreach ($p in $plan) { if ([IO.File]::Exists($p.to) -and -not $p.mutable -and -not $orphan) { Say "Replaced until removal, a copy is kept: $($p.to)" } }
        $state = @{ version = 1; release = $Manifest.version; complete = $false; mode = $choice; game = $gamePath; profile = $profilePath; ownReShade = $own; date = (Get-Date -Format 's'); files = @(); dirs = @(); logs = @() }
        if (-not $orphan) { $state.logs = Get-Logs $gamePath $profilePath $own }
        $modes = @(); if ($orphan) { foreach ($m in 'DLAA', 'Quality', 'Balanced') { $try = Join-Path $work 'try.sgr'; New-GardenRules $gamePath $try $m; $modes += Hash $try } }
        $ours = { param($p, $h) $leaf = Split-Path $p.to -Leaf
            if (-not $orphan) { $false }
            elseif ($leaf -eq 'dxgi.dll' -or $leaf -like 'ReShade*.ini') { $orphanReShade }
            elseif ($leaf -like '*.sgr') { $h -eq $p.hash -or $modes -contains $h }
            else { $true } }
        if ($orphan) { $state.dirs = @([IO.Path]::Combine($bin, 'GardenRT'), [IO.Path]::Combine($mods, 'Garden'), [IO.Path]::Combine($mods, 'GardenLamps'), $over) }
        $n = 0
        try { foreach ($p in $plan) {
            $old = Hash $p.to; $backup = $null; $attributes = 0
            if ($old -and (& $ours $p $old)) { $old = $null }
            if ($old) {
                $attributes = [int][IO.File]::GetAttributes($p.to)
                $backup = "backup\$n-$(Split-Path $p.to -Leaf)"; $copy = Join-Path $StateDir $backup
                Invoke-Patient { [IO.File]::Copy($p.to, $copy) }
                if ((Hash $copy) -ne $old) { Stop-Here "Backup failed: $($p.to)." }
            }
            for ($d = Split-Path $p.to -Parent; -not [IO.Directory]::Exists($d) -and $state.dirs -notcontains $d; $d = Split-Path $d -Parent) { $state.dirs += $d }
            $state.files += @{ path = $p.to; old = $old; new = $p.hash; backup = $backup; attributes = $attributes; mutable = $p.mutable }; $n++
        } } catch { Remove-StateDir; Stop-Here "$($_.Exception.GetBaseException().Message)$(if ($previous) { ' The version installed before was removed, run INSTALL.cmd again.' } else { ' Nothing was changed.' })" }
        # The add-on writes its logs here, removal takes the folder away again.
        $logs = [IO.Path]::Combine($bin, 'GardenRT', 'logs'); if ($orphan -or -not [IO.Directory]::Exists($logs)) { $state.dirs += $logs }
        # Parents first, so that removal can go backwards.
        $state.dirs = @($state.dirs | Sort-Object { $_.Length })
        Save-State $state
        Assert-NotRunning $gamePath
        try {
            foreach ($d in $state.dirs) { [void][IO.Directory]::CreateDirectory($d) }
            foreach ($p in $plan) {
                Put-File $p.from $p.to
                [IO.File]::SetAttributes($p.to, 'Normal')
                if ((Hash $p.to) -ne $p.hash) { Stop-Here "Copy failed: $($p.to)" }
            }
            $state.complete = $true; Save-State $state; $removed = $false
        } catch {
            $why = $_.Exception.GetBaseException().Message
            $left = Undo (Read-State)
            if ($left.Count -eq 0) { Remove-StateDir }
            Stop-Here "$why The changes were taken back.$(if ($previous) { ' The version installed before was removed, run INSTALL.cmd again.' })"
        }
        Test-Options $profilePath
        Say ''; Say "Garden RT is installed, mode $choice. Start the game in the usual way."
        Say 'Change the mode with INSTALL.cmd. If something goes wrong, REPORT.cmd collects the logs.'
    } finally {
        if ($removed) {
            # The old version is gone and the new one did not get in. The player's own settings are only here.
            $mine = @('garden-rt.ini', 'ReShade.ini', 'ReShadePreset.ini' | Where-Object { [IO.File]::Exists((Join-Path $work $_)) })
            if ($mine.Count) { $aside = "$(Get-Aside)-settings"; [void][IO.Directory]::CreateDirectory($aside); foreach ($f in $mine) { [IO.File]::Copy((Join-Path $work $f), (Join-Path $aside $f)) }; Warn "Your settings were saved to $aside" }
        }
        if ([IO.Directory]::Exists($work)) { try { Invoke-Patient { [IO.Directory]::Delete($work, $true) } } catch { Warn "A temporary folder could not be removed: $work" } }
    }
}

function Show-Status {
    $s = Read-State
    if ($null -eq $s) { Say 'Garden RT is not installed.'; return }
    Say "Garden RT $($s.release), mode $($s.mode), installed $($s.date)"; Say "Game      $($s.game)"; Say "Profile   $($s.profile)"
    Get-FileStates $s | ForEach-Object { Say $_ }
    $log = [IO.Path]::Combine($s.game, 'Game', 'Bin', 'GardenRT', 'logs', 'garden-rt.log')
    if ([IO.File]::Exists($log)) { Say "Log       $log, $([IO.File]::GetLastWriteTime($log).ToString('yyyy-MM-dd HH:mm'))" } else { Say 'The game was not started with the mod yet.' }
}

try {
    if ("$Game$UserFolder$ReShade$Dlss".Contains('"')) { Stop-Here 'Write folders without a backslash at the end, for example -Game "D:\Games\The Sims 4". Nothing was changed.' }
    switch ($Action) { 'install' { Install-Garden } 'uninstall' { Uninstall-Garden } 'status' { Show-Status } 'mode' { Switch-Mode } 'report' { New-Report } }
    exit 0
} catch {
    Write-Host ''; Write-Host $_.Exception.Message -ForegroundColor Red
    if (-not ($_.Exception -is [InvalidOperationException])) { Write-Host $_.ScriptStackTrace }
    exit 1
}
