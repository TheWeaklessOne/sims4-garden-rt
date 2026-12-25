# Downloads what the build needs and cannot ship: the ReShade add-on headers and
# the NVIDIA DLSS SDK headers with its static library. Both keep their own licences.
param([string]$Destination = (Join-Path $PSScriptRoot '..\external'))
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

function Get-Folder([string]$Repository, [string]$Tag, [string]$Path, [string]$Filter, [string]$Target) {
    New-Item -ItemType Directory -Force -Path $Target | Out-Null
    $list = Invoke-RestMethod "https://api.github.com/repos/$Repository/contents/${Path}?ref=$Tag" -UseBasicParsing
    foreach ($file in $list | Where-Object { $_.name -like $Filter }) {
        Invoke-WebRequest $file.download_url -OutFile (Join-Path $Target $file.name) -UseBasicParsing
    }
}
# ReShade 6.9.1 loads add-ons of the 6.8.0 interface, and the release was tested with that one.
Get-Folder 'crosire/reshade' 'v6.8.0' 'include' '*.hpp' (Join-Path $Destination 'reshade')
Get-Folder 'NVIDIA/DLSS' 'v310.9.16' 'include' '*.h' (Join-Path $Destination 'ngx\include')
Get-Folder 'NVIDIA/DLSS' 'v310.9.16' 'lib/Windows_x86_64/x64' 'nvsdk_ngx_s.lib' (Join-Path $Destination 'ngx')
$library = Join-Path $Destination 'ngx\nvsdk_ngx_s.lib'
if ((Get-FileHash -LiteralPath $library -Algorithm SHA256).Hash -ne '7B9A5239C1145AF5F645AB472AA066F9EA79DB36AC819562312AAE69D65F3765') { throw 'nvsdk_ngx_s.lib is not the file of DLSS SDK 310.9.16' }
"Ready: $Destination"
