# Writes the SHA-256 of every file in payload\ into manifest.json. Run it after a build.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent; $path = Join-Path $root 'manifest.json'
$m = [IO.File]::ReadAllText($path) | ConvertFrom-Json
$rows = Get-ChildItem (Join-Path $root 'payload') -File | Sort-Object Name | ForEach-Object { '    "payload\\{0}": "{1}"' -f $_.Name, (Get-FileHash -LiteralPath $_.FullName).Hash.ToLower() }
$text = [IO.File]::ReadAllText($path)
$text = [regex]::Replace($text, '(?s)"payload": \{.*?\}', { param($x) "`"payload`": {`n" + ($rows -join ",`n") + "`n  }" })
[IO.File]::WriteAllText($path, $text)
"Garden RT $($m.version): $(@($rows).Count) files"
