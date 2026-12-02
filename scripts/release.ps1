<#
One-command release packager for Omok (15x15 Renju Bot & Web Analysis Launcher).
Usage:
  pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/release.ps1 [-Version <ver>]

Steps:
  1. Build Release C++ engine (omok_bot.exe) and run all CTest suites.
  2. Build optimized Nuitka onefile launcher (build/launcher/dist/Omok.exe).
  3. Package dist/Omok-<version>.zip (Omok.exe + README-usage.txt + LICENSE if present).
  4. Generate dist/SHA256SUMS.txt.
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

Write-Host "=== [1/4] Building Release engine & running C++ tests (version: $SafeVersion) ==="
& pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo "scripts\build.ps1") -Config Release -Test
if ($LASTEXITCODE -ne 0) {
    throw "Release engine build/test failed (exit $LASTEXITCODE)."
}
if (-not (Test-Path $EngineExe)) {
    throw "Expected Release engine not found at $EngineExe"
}

Write-Host "=== [2/4] Building Omok.exe launcher ==="
& pwsh -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Repo "tools\launcher\build.ps1") -Engine $EngineExe -Version $SafeVersion
if ($LASTEXITCODE -ne 0) {
    throw "Launcher build failed (exit $LASTEXITCODE)."
}
if (-not (Test-Path $LauncherExe)) {
    throw "Expected launcher executable not found at $LauncherExe"
}

Write-Host "=== [3/4] Packaging dist/Omok-$SafeVersion.zip ==="
$StageDir = Join-Path $Repo "build\release-pkg\Omok-$SafeVersion"
if (Test-Path $StageDir) { Remove-Item -Recurse -Force $StageDir }
New-Item -ItemType Directory -Force -Path $StageDir | Out-Null
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null

Copy-Item -Path $LauncherExe -Destination (Join-Path $StageDir "Omok.exe")

$readmeContent = @"
============================================================
  Omok - 15x15 Renju AI & Web Analysis / Match Launcher
  Version: $SafeVersion
============================================================

1. How to Run
   - Double-click Omok.exe to start the local server automatically
     and open the Renju match/analysis UI in your default browser.
   - No Python or separate runtime installation is required;
     the C++ Renju engine (omok_bot.exe) is bundled inside the executable.
   - Closing all open browser tabs automatically shuts down the program
     shortly afterward.

2. Windows SmartScreen ("Windows protected your PC") Notice
   - This release is a non-commercial open-source build without a code
     signing certificate, so Windows Defender SmartScreen may display a
     blue warning dialog on first launch.
   - To run:
       (1) Click [More info] in the warning dialog
       (2) Click the [Run anyway] button that appears below
   - Alternatively, right-click Omok.exe -> [Properties] -> check [Unblock]
     at the bottom -> click [OK].
   - You can verify file integrity using the bundled SHA256SUMS.txt:
       PowerShell: Get-FileHash Omok.exe -Algorithm SHA256

3. Custom Bots & Online Matches
   - Create a bots\ folder next to Omok.exe and place other bot .exe files
     inside, or upload a .exe file directly from the web UI to play matches.
   - Create or join a room from the [Remote Match] tab in the web UI.

4. Advanced CLI Options (Command Prompt / PowerShell)
   - Omok.exe --port 8080        : Run on the specified port
   - Omok.exe --no-browser       : Do not open a browser automatically
   - Omok.exe --keep-alive       : Keep the server running after closing tabs
   - Omok.exe --engine path.exe  : Specify an external omok_bot.exe

5. Configuration and Log File Locations
   - %APPDATA%\Omok\settings.json
   - %APPDATA%\Omok\launcher.log
"@
$readmePath = Join-Path $StageDir "README-usage.txt"
# Write UTF-8 with BOM and CRLF for clean display in Windows Notepad
$utf8Bom = New-Object System.Text.UTF8Encoding($true)
[System.IO.File]::WriteAllText($readmePath, ($readmeContent -replace "`r?`n", "`r`n") + "`r`n", $utf8Bom)

# Include LICENSE if present in repository root
foreach ($licName in "LICENSE", "LICENSE.txt", "LICENSE.md") {
    $licSrc = Join-Path $Repo $licName
    if (Test-Path $licSrc) {
        Copy-Item -Path $licSrc -Destination (Join-Path $StageDir $licName)
        break
    }
}

$ZipName = "Omok-$SafeVersion.zip"
$ZipPath = Join-Path $DistDir $ZipName
if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }
Compress-Archive -Path (Join-Path $StageDir "*") -DestinationPath $ZipPath -CompressionLevel Optimal -Force

Write-Host "=== [4/4] Generating dist/SHA256SUMS.txt ==="
$zipHash = (Get-FileHash -Path $ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$exeHash = (Get-FileHash -Path $LauncherExe -Algorithm SHA256).Hash.ToLowerInvariant()
$sumsPath = Join-Path $DistDir "SHA256SUMS.txt"
$sumsLines = @(
    "$zipHash  $ZipName",
    "$exeHash  Omok.exe"
)
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($sumsPath, ($sumsLines -join "`n") + "`n", $utf8NoBom)

$engineSize = (Get-Item $EngineExe).Length
$exeSize = (Get-Item $LauncherExe).Length
$zipSize = (Get-Item $ZipPath).Length

Write-Host ""
Write-Host "Release packaging complete:"
Write-Host ("  Version     : {0}" -f $SafeVersion)
Write-Host ("  omok_bot.exe: {0:N0} bytes ({1:N1} KB)" -f $engineSize, ($engineSize / 1KB))
Write-Host ("  Omok.exe    : {0:N0} bytes ({1:N2} MB)" -f $exeSize, ($exeSize / 1MB))
Write-Host ("  Release zip : {0} ({1:N0} bytes, {2:N2} MB)" -f $ZipPath, $zipSize, ($zipSize / 1MB))
Write-Host ("  Checksums   : {0}" -f $sumsPath)
Get-Content $sumsPath | ForEach-Object { Write-Host "    $_" }
