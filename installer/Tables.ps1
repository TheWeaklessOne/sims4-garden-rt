# Builds the parts of Garden RT that come from the player's own game files.
# Nothing of the game is stored in this package, only the numbers in settings.json.
Set-StrictMode -Version 2
if (-not ('GardenTables' -as [type])) { Add-Type -TypeDefinition ([IO.File]::ReadAllText((Join-Path $PSScriptRoot 'GardenTables.cs'))) }

function Get-GardenSettings { [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'settings.json')) | ConvertFrom-Json }

function Read-GameTable([string]$Game, [string]$Group) {
    $id = [Convert]::ToUInt32($Group, 16)
    foreach ($mask in 'ClientDeltaBuild*.package', 'ClientFullBuild*.package') {
        foreach ($file in @([IO.Directory]::GetFiles([IO.Path]::Combine($Game, 'Data', 'Client'), $mask) | Sort-Object)) {
            $data = [GardenTables]::Read($file, $id)
            if ($null -ne $data) { return ,$data }
        }
    }
    throw "The game has no settings table $Group"
}

function New-GardenLight([string]$Game, [string]$Out) {
    $groups = @(); $rows = @()
    foreach ($t in (Get-GardenSettings).tables) {
        $data = Read-GameTable $Game $t.group
        foreach ($v in $t.values) { [GardenTables]::Set($data, $t.name, 0, $v[0], [single[]]@($v[1]), [single[]]@($v[2])) }
        $groups += [Convert]::ToUInt32($t.group, 16); $rows += ,$data
    }
    [GardenTables]::Write($Out, [uint32[]]$groups, [byte[][]]$rows)
}

# Share is the part of the game's filling light that stays, Color its tint.
function New-GardenInterior([string]$Game, [string]$Out, $Share, $Color, $Threshold) {
    $s = (Get-GardenSettings).interior
    if ($null -eq $Share) { $Share = $s.ours.share }
    if ($null -eq $Color) { $Color = $s.ours.color }
    if ($null -eq $Threshold) { $Threshold = $s.ours.threshold }
    $data = Read-GameTable $Game $s.group
    for ($i = 0; $i -lt $s.intensity.Count; $i++) {
        [GardenTables]::Set($data, $s.light, $i, 'Intensity', [single[]]@($s.intensity[$i]), [single[]]@($s.intensity[$i] * $Share))
        [GardenTables]::Set($data, $s.light, $i, 'Color', [single[]]$s.color[$i], [single[]]$Color)
    }
    [GardenTables]::Set($data, $s.general, 0, 'LightRigBBBThreshold', [single[]]@($s.threshold), [single[]]@($Threshold))
    [GardenTables]::Write($Out, [uint32[]]@([Convert]::ToUInt32($s.group, 16)), [byte[][]]@(,$data))
}

function New-GardenRules([string]$Game, [string]$Out, [string]$Mode) {
    $s = Get-GardenSettings
    $enc = [Text.Encoding]::GetEncoding(28591)
    $lines = $enc.GetString([IO.File]::ReadAllBytes([IO.Path]::Combine($Game, 'Game', 'Bin', 'GraphicsRules.sgr'))) -split "`n"
    $left = [Collections.ArrayList]@($s.rules); $option = ''; $setting = ''
    $out2 = New-Object Collections.Generic.List[string]
    foreach ($line in $lines) {
        $w = @($line.Trim() -split '\s+')
        if ($w[0] -eq 'option' -and $w.Count -gt 1) { $option = $w[1]; $setting = '' }
        elseif ($w[0] -eq 'end') { $option = ''; $setting = '' }
        elseif ($w[0] -eq 'setting' -and $w.Count -gt 1) { $setting = $w[1] }
        elseif ($w[0] -eq 'prop' -and $w.Count -eq 4 -and $option) {
            $rule = @($left | Where-Object { $_[0] -ceq $option -and $_[1] -ceq $setting -and $_[2] -ceq $w[2] })
            if ($rule.Count) {
                $r = $rule[0]
                if ($w[3] -cne $r[3]) { throw [InvalidOperationException]"GraphicsRules.sgr has another value for $($r[2]). This game version needs a newer Garden RT." }
                $now = $r[4]; if ($now -eq 'RATIO') { $now = $s.ratios.$Mode }
                $at = $line.LastIndexOf($r[3], [StringComparison]::Ordinal)
                $line = $line.Substring(0, $at) + $now + $line.Substring($at + $r[3].Length)
                $left.Remove($r)
            }
        }
        elseif ($line.Trim() -ceq 'log "Finished Config File"') { $out2.Add("logSystemInfo `"TS4 quality profile: garden`"`r") }
        $out2.Add($line)
    }
    if ($left.Count) { throw [InvalidOperationException]"GraphicsRules.sgr has no $($left[0][2]). This game version needs a newer Garden RT." }
    [IO.File]::WriteAllBytes($Out, $enc.GetBytes(($out2 -join "`n")))
}
