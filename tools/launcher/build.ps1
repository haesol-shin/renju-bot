<#
Builds Omok.exe (Nuitka onefile) from tools/launcher/main.py.
  pwsh -NoProfile -ExecutionPolicy Bypass -File tools/launcher/build.ps1 [-Engine path\omok_bot.exe] [-NoBundle] [-Console]
Nuitka is installed into a private venv (build/launcher/venv) if the current python lacks it.
Output: build/launcher/dist/Omok.exe
#>
param(
    [string]$Engine = "",
    [switch]$NoBundle,   # do not embed omok_bot.exe (place it beside Omok.exe instead)
    [switch]$Console     # keep the console window (debugging)
)
$ErrorActionPreference = "Stop"
$Repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Out = Join-Path $Repo "build\launcher"
$Dist = Join-Path $Out "dist"
New-Item -ItemType Directory -Force -Path $Dist | Out-Null

$sys = (Get-Command python -ErrorAction SilentlyContinue)
if (-not $sys) { throw "python not found. Install Python 3.8+ (python.org) and retry." }
$py = $sys.Source
& $py -c "import nuitka" 2>$null
if ($LASTEXITCODE -ne 0) {
    $venv = Join-Path $Out "venv"
    if (-not (Test-Path "$venv\Scripts\python.exe")) {
        Write-Host "Nuitka not installed; creating venv at $venv (pip install nuitka)"
        & $py -m venv $venv
        if ($LASTEXITCODE -ne 0) { throw "venv creation failed. Manual: pip install nuitka" }
    }
    $py = "$venv\Scripts\python.exe"
    & $py -m pip install --quiet nuitka ordered-set zstandard
    if ($LASTEXITCODE -ne 0) { throw "pip install nuitka failed. Manual: python -m pip install nuitka" }
}

$args = @(
    "-m", "nuitka", "--onefile", "--assume-yes-for-downloads", "--remove-output",
    "--output-dir=$Dist", "--output-filename=Omok.exe",
    "--include-package=tools.server", "--include-module=tools.renju_referee", "--include-module=tools.bridge", "--include-module=tools",
    "--include-data-dir=$Repo\tools\server\static=tools/server/static",
    "--include-data-files=$Repo\tools\bridge.py=tools/bridge.py",
    "--nofollow-import-to=tkinter", "--nofollow-import-to=unittest", "--nofollow-import-to=test",
    "--company-name=Omok", "--product-name=Omok", "--file-version=1.0.0.0", "--product-version=1.0.0.0"
)
if (-not $Console) { $args += "--windows-console-mode=disable" }
if (-not $NoBundle) {
    if (-not $Engine) {
        foreach ($c in "build\release\omok_bot.exe", "build\Release\omok_bot.exe", "omok_bot.exe") {
            if (Test-Path (Join-Path $Repo $c)) { $Engine = Join-Path $Repo $c; break }
        }
    }
    if (-not $Engine -or -not (Test-Path $Engine)) {
        throw "omok_bot.exe not found. Build it first (scripts\build.ps1 -Config Release), pass -Engine, or use -NoBundle."
    }
    $args += "--include-data-files=$((Resolve-Path $Engine).Path)=omok_bot.exe"
}
$args += (Join-Path $PSScriptRoot "main.py")

Push-Location $Repo
try { & $py @args } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) { throw "Nuitka build failed (exit $LASTEXITCODE)." }
$exe = Join-Path $Dist "Omok.exe"
"{0}  {1:N1} MB" -f $exe, ((Get-Item $exe).Length / 1MB)
