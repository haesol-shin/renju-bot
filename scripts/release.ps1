<#
One-command release build for Omok (15x15 Renju Bot & Web Analysis Launcher).
Usage:
  pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/release.ps1 [-Version <ver>]

Steps:
  1. Build Release C++ engine (omok_bot.exe) and run all CTest suites.
  2. Build optimized Nuitka onefile launcher (build/launcher/dist/Omok.exe).
  3. Copy it to dist/Omok.exe and write dist/SHA256SUMS.txt.
Upload both files as GitHub release assets; usage notes go in the release notes.
#>
param(
    [string]$Version = ""
)
$ErrorActionPreference = "Stop"

$Repo = Split-Path -Parent $PSScriptRoot
$DistDir = Join-Path $Repo "dist"
$EngineExe = Join-Path $Repo "build\release\omok_bot.exe"
$LauncherExe = Join-Path $Repo "build\launcher\dist\Omok.exe"

# Resolve version from git describe when not explicitly provided
if (-not $Version) {
    try {
        $rawVer = (& git -C $Repo describe --tags --always 2>$null)
        if ($LASTEXITCODE -eq 0 -and $rawVer) {
            $Version = ($rawVer | Select-Object -First 1).Trim()
        }
    } catch { }
}
if (-not $Version) {
    $Version = "0.0.0-dev"
}
$SafeVersion = ($Version -replace '[^A-Za-z0-9._-]', '-')

Write-Host "=== [1/3] Building Release engine & running C++ tests (version: $SafeVersion) ==="
& pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo "scripts\build.ps1") -Config Release -Test
if ($LASTEXITCODE -ne 0) {
    throw "Release engine build/test failed (exit $LASTEXITCODE)."
}
if (-not (Test-Path $EngineExe)) {
    throw "Expected Release engine not found at $EngineExe"
}

Write-Host "=== [2/3] Building Omok.exe launcher ==="
& pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo "tools\launcher\build.ps1") -Engine $EngineExe -Version $SafeVersion
if ($LASTEXITCODE -ne 0) {
    throw "Launcher build failed (exit $LASTEXITCODE)."
}
if (-not (Test-Path $LauncherExe)) {
    throw "Expected launcher executable not found at $LauncherExe"
}

Write-Host "=== [3/3] Copying dist/Omok.exe and writing SHA256SUMS.txt ==="
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
$DistExe = Join-Path $DistDir "Omok.exe"
Copy-Item -Path $LauncherExe -Destination $DistExe -Force

$exeHash = (Get-FileHash -Path $DistExe -Algorithm SHA256).Hash.ToLowerInvariant()
$sumsPath = Join-Path $DistDir "SHA256SUMS.txt"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($sumsPath, "$exeHash  Omok.exe`n", $utf8NoBom)

$exeSize = (Get-Item $DistExe).Length
Write-Host ""
Write-Host "Release build complete:"
Write-Host ("  Version  : {0}" -f $SafeVersion)
Write-Host ("  Omok.exe : {0} ({1:N2} MB)" -f $DistExe, ($exeSize / 1MB))
Write-Host ("  SHA256   : {0}" -f $exeHash)
