<#
.SYNOPSIS
  One-line SPRT: pwsh scripts/sprt.ps1 -Base old.exe -Test new.exe -Preset stc|ltc
  stc = fixed nodes on both sides (CPU-load independent); ltc = real 1650ms clock, 2 workers.
  Defaults to balanced openings (tools/openings/balanced.txt); pass -OpeningMode rif26 for RIF-26.
  Extra arena flags can be appended, e.g. -Extra '--max-games 200 --elo1 5'.
#>
param(
    [Parameter(Mandatory)][string]$Base,
    [Parameter(Mandatory)][string]$Test,
    [ValidateSet('stc', 'ltc')][string]$Preset = 'stc',
    [int]$Nodes = 0,
    [int]$Workers = 0,
    [string]$OpeningsFile = '',
    [ValidateSet('', 'file', 'rif26', 'suite', 'none')][string]$OpeningMode = '',
    [string]$Out = '',
    [string]$Extra = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$arena = Join-Path $root 'tools/arena.py'
$argv = @($arena, '--bot-a', $Test, '--bot-b', $Base, '--name-a', 'test', '--name-b', 'base',
          '--preset', $Preset, '--markdown')
if ($Nodes -gt 0) { $argv += @('--nodes', $Nodes) }
if ($Workers -gt 0) { $argv += @('--workers', $Workers) }
if ($OpeningsFile) { $argv += @('--openings-file', $OpeningsFile) }
if ($OpeningMode) { $argv += @('--opening-mode', $OpeningMode) }
if (-not $Out) {
    $dir = Join-Path $root 'tools/out'
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $Out = Join-Path $dir ("sprt-$Preset-" + (Get-Date -Format 'MMdd-HHmmss') + '.jsonl')
}
$argv += @('--out', $Out)
if ($Extra) { $argv += ($Extra -split '\s+' | Where-Object { $_ }) }
& python @argv
exit $LASTEXITCODE
