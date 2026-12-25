# Packs the committed files a player needs into dist\Garden-RT-v<version>.zip and writes its SHA-256.
# Refuses uncommitted changes, wrong hashes or versions, and anything that names a private folder or address.
$ErrorActionPreference = 'Stop'; Add-Type -AssemblyName System.IO.Compression.FileSystem
$root = Split-Path $PSScriptRoot; Set-Location $root
$m = [IO.File]::ReadAllText("$root\manifest.json") | ConvertFrom-Json; $tag = "v$($m.version)"
if (git status --porcelain) { throw 'Commit first, the package is made from the commit.' }
$problems = @()
foreach ($p in $m.payload.PSObject.Properties) { if ((Get-FileHash -LiteralPath $p.Name).Hash -ne $p.Value) { $problems += "$($p.Name) does not fit manifest.json" } }
if ([IO.File]::ReadAllText("$root\src\version.h") -notmatch ('GARDEN_VERSION "' + [regex]::Escape($m.version) + '"')) { $problems += 'src\version.h has another version' }
if ([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes("$root\payload\garden-rt.addon64")).IndexOf($m.version) -lt 0) { $problems += 'the add-on was built with another version' }
foreach ($n in 'README.md', 'AGENTS.md', 'llms.txt') { foreach ($x in [regex]::Matches([IO.File]::ReadAllText("$root\$n"), '(?<=/|-)v\d+\.\d+\.\d+(-rc\.\d+)?(?=/|\.zip|\)|#)')) { if ($x.Value -ne $tag -and $x.Value -ne 'v310.9.16') { $problems += "$n names $($x.Value)" } } }

$bad = '(?i)[a-z]:[\\/]+(Projects|Desk|Users)[\\/][^\x00-\x1f"]{0,60}|[a-z0-9._%+-]+@(gmail|yandex|mail|outlook)\.[a-z]+|gh[pousr]_[A-Za-z0-9]{20,}|\.pdb\b|' + [regex]::Escape($env:COMPUTERNAME)
$latin = [Text.Encoding]::GetEncoding(28591)
foreach ($f in git ls-files) {
    $parts = @(, [IO.File]::ReadAllBytes("$root\$f"))
    if ($f -like '*.ts4script') {
        $z = [IO.Compression.ZipFile]::OpenRead("$root\$f")
        foreach ($e in $z.Entries) { $o = New-Object IO.MemoryStream; $s = $e.Open(); $s.CopyTo($o); $s.Dispose(); $parts += , $o.ToArray() }
        $z.Dispose()
    }
    foreach ($p in $parts) {
        $t = $latin.GetString($p); $texts = @($t)
        if ($f -match '\.(addon64|ts4script)$') { $texts += ($t -replace '\x00', ''); if ($t -match 'MSVCP140|VCRUNTIME140') { $problems += "$f needs the Visual C++ runtime" } }
        foreach ($x in $texts) { foreach ($h in [regex]::Matches($x, $bad)) { if ($f -ne 'tools/Make-Package.ps1' -and $h.Value -notlike '*$env:*') { $problems += "$f : $($h.Value)" } } }
    }
}
if ($problems) { $problems | Sort-Object -Unique | ForEach-Object { Write-Host "! $_" -ForegroundColor Yellow }; exit 1 }

[void][IO.Directory]::CreateDirectory("$root\dist"); $zip = "dist\Garden-RT-$tag.zip"
git archive --format=zip --prefix="Garden-RT-$tag/" -o $zip HEAD INSTALL.cmd UNINSTALL.cmd REPORT.cmd garden-rt.ps1 manifest.json installer payload licenses LICENSE README.md AGENTS.md CHANGELOG.md
if ($LASTEXITCODE) { exit 1 }
$hash = (Get-FileHash -LiteralPath $zip).Hash.ToLower()
[IO.File]::WriteAllText("$root\$zip.sha256", "$hash  $(Split-Path $zip -Leaf)`n")
"$hash  $zip  $((Get-Item $zip).Length) bytes"
