param(
    [ValidateSet("Debug", "Release")]
    [string]$Config = "Debug",
    [switch]$Test,
    [switch]$Run,
    [switch]$Clean
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $RepoRoot "build\$($Config.ToLower())"

if ($Clean -and (Test-Path $BuildDir)) {
    Remove-Item -Recurse -Force $BuildDir
}
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null

# Locate Visual Studio BuildTools / MSVC via vswhere
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    throw "vswhere.exe not found. Ensure Visual Studio BuildTools or MSVC is installed."
}

$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    $vsPath = & $vswhere -latest -products * -property installationPath
}
if (-not $vsPath) {
    throw "Visual Studio installation not found."
}

$vsDevCmd = Join-Path $vsPath "Common7\Tools\VsDevCmd.bat"
if (-not (Test-Path $vsDevCmd)) {
    throw "VsDevCmd.bat not found at $vsDevCmd"
}

$cmdSteps = @(
    "call `"$vsDevCmd`" -arch=x64 -host_arch=x64 -startdir=none >nul",
    "cmake -S `"$RepoRoot`" -B `"$BuildDir`" -G Ninja -DCMAKE_BUILD_TYPE=$Config",
    "cmake --build `"$BuildDir`""
)

if ($Test) {
    $cmdSteps += "ctest --test-dir `"$BuildDir`" --output-on-failure"
}

if ($Run) {
    $exePath = Join-Path $BuildDir "omok_bot.exe"
    $cmdSteps += "`"$exePath`""
}

$fullCmd = $cmdSteps -join " && "
& cmd.exe /c $fullCmd
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}
