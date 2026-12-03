<#
Builds Omok.exe (Nuitka onefile) from tools/launcher/main.py.
  pwsh -NoProfile -ExecutionPolicy Bypass -File tools/launcher/build.ps1 [-Engine path\omok_bot.exe] [-Version 1.0.0.0] [-Icon path\icon.ico] [-NoBundle] [-Console]
Nuitka, zstandard and pywebview (WebView2 app window) are installed into a private venv (build/launcher/venv) if the current python lacks them.
Static UI files are minified into build/launcher/static-min/ at build time without modifying tools/server/static/.
Output: build/launcher/dist/Omok.exe
#>
param(
    [string]$Engine = "",
    [string]$Version = "",
    [string]$Icon = "",
    [switch]$NoBundle,   # do not embed omok_bot.exe (place it beside Omok.exe instead)
    [switch]$Console     # keep the console window (debugging)
)
$ErrorActionPreference = "Stop"
$Repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Out = Join-Path $Repo "build\launcher"
$Dist = Join-Path $Out "dist"
$StaticMin = Join-Path $Out "static-min"
New-Item -ItemType Directory -Force -Path $Dist | Out-Null

$sys = (Get-Command python -ErrorAction SilentlyContinue)
if (-not $sys) { throw "python not found. Install Python 3.8+ (python.org) and retry." }
$py = $sys.Source
& $py -c "import nuitka, zstandard, webview" 2>$null
if ($LASTEXITCODE -ne 0) {
    $venv = Join-Path $Out "venv"
    if (-not (Test-Path "$venv\Scripts\python.exe")) {
        Write-Host "Nuitka/zstandard/pywebview not installed; creating venv at $venv"
        & $py -m venv $venv
        if ($LASTEXITCODE -ne 0) { throw "venv creation failed. Manual: pip install nuitka ordered-set zstandard pywebview" }
    }
    $py = "$venv\Scripts\python.exe"
    & $py -c "import nuitka, zstandard, webview" 2>$null
    if ($LASTEXITCODE -ne 0) {
        & $py -m pip install --quiet nuitka ordered-set zstandard pywebview
        if ($LASTEXITCODE -ne 0) { throw "pip install nuitka/zstandard/pywebview failed." }
    }
}

# Verify zstandard is importable for onefile compression
& $py -c "import zstandard; print('zstandard:', zstandard.__version__)"
if ($LASTEXITCODE -ne 0) { throw "zstandard is required for Nuitka onefile compression." }

# Derive 4-part Windows PE version (M.m.p.b) from -Version or git describe
function ConvertTo-WinVersion([string]$Raw) {
    if ($Raw -match '(\d+)\.(\d+)\.(\d+)(?:[\.\-](\d+))?') {
        $b = if ($Matches[4]) { $Matches[4] } else { "0" }
        return "$($Matches[1]).$($Matches[2]).$($Matches[3]).$b"
    }
    if ($Raw -match '(\d+)\.(\d+)') {
        return "$($Matches[1]).$($Matches[2]).0.0"
    }
    return "1.0.0.0"
}

if (-not $Version) {
    try {
        $gitDesc = (& git -C $Repo describe --tags --always 2>$null)
        if ($LASTEXITCODE -eq 0 -and $gitDesc) { $Version = ($gitDesc | Select-Object -First 1).Trim() }
    } catch { }
}
$WinVersion = ConvertTo-WinVersion $Version

# Stage and conservatively minify static HTML/CSS/JS without modifying source files
if (Test-Path $StaticMin) { Remove-Item -Recurse -Force $StaticMin }
New-Item -ItemType Directory -Force -Path $StaticMin | Out-Null

$minifyPy = @'
import pathlib, re, shutil, sys

src_dir = pathlib.Path(sys.argv[1])
dst_dir = pathlib.Path(sys.argv[2])

def minify_css(css: str) -> str:
    out, i, n = [], 0, len(css)
    while i < n:
        ch = css[i]
        if ch in ('"', "'"):
            q = ch; out.append(ch); i += 1
            while i < n:
                c = css[i]; out.append(c); i += 1
                if c == '\\' and i < n: out.append(css[i]); i += 1
                elif c == q: break
        elif ch == '/' and i + 1 < n and css[i + 1] == '*':
            end = css.find('*/', i + 2)
            i = n if end == -1 else end + 2
        else:
            out.append(ch); i += 1
    s = ''.join(out)
    s = re.sub(r'[ \t\r\n]+', ' ', s)
    s = re.sub(r'\s*([{};,>])\s*', r'\1', s)
    s = re.sub(r':\s+', ':', s)
    s = s.replace(';}', '}')
    return s.strip()

def minify_js(js: str) -> str:
    out, i, n = [], 0, len(js)
    prev_non_ws = ''
    regex_prev = set('(=,:[!&|?;{}+-*~^%<>')
    while i < n:
        ch = js[i]
        if ch in ('"', "'", '`'):
            q = ch; out.append(ch); i += 1
            while i < n:
                c = js[i]; out.append(c); i += 1
                if c == '\\' and i < n: out.append(js[i]); i += 1
                elif c == q: break
            prev_non_ws = q
        elif ch == '/' and i + 1 < n and js[i + 1] == '/':
            nl = js.find('\n', i + 2)
            if nl == -1: break
            out.append('\n'); i = nl + 1; prev_non_ws = '\n'
        elif ch == '/' and i + 1 < n and js[i + 1] == '*':
            end = js.find('*/', i + 2)
            if end == -1: break
            out.append('\n' if '\n' in js[i:end] else ' ')
            i = end + 2
        elif ch == '/' and (prev_non_ws in regex_prev or prev_non_ws in ('', '\n')):
            j = i + 1; in_cls = False; found = False
            while j < n and js[j] != '\n':
                c = js[j]
                if c == '\\': j += 2; continue
                if c == '[': in_cls = True
                elif c == ']': in_cls = False
                elif c == '/' and not in_cls: found = True; j += 1; break
                j += 1
            if found:
                out.append(js[i:j]); i = j; prev_non_ws = '/'
            else:
                out.append(ch); i += 1; prev_non_ws = ch
        else:
            out.append(ch); i += 1
            if ch not in ' \t\r': prev_non_ws = ch
    lines = [ln.strip() for ln in ''.join(out).splitlines()]
    return '\n'.join(ln for ln in lines if ln)

def minify_html(html: str) -> str:
    pattern = re.compile(
        r'(<(?:style|script|pre|textarea)\b[^>]*>)(.*?)(</(?:style|script|pre|textarea)>)',
        re.IGNORECASE | re.DOTALL,
    )
    pos = 0
    parts = []
    def min_chunk(txt: str) -> str:
        txt = re.sub(r'<!--.*?-->', '', txt, flags=re.DOTALL)
        lines = [ln.strip() for ln in txt.splitlines()]
        return '\n'.join(ln for ln in lines if ln)
    for m in pattern.finditer(html):
        parts.append(min_chunk(html[pos:m.start()]))
        open_t, body, close_t = m.group(1), m.group(2), m.group(3)
        tag = open_t[1:].split()[0].rstrip('>').lower()
        if tag == 'style':
            body = minify_css(body)
        elif tag == 'script':
            body = minify_js(body)
        parts.append(open_t + body + close_t)
        pos = m.end()
    parts.append(min_chunk(html[pos:]))
    return '\n'.join(p for p in parts if p)

total_before = 0
total_after = 0
for p in sorted(src_dir.rglob('*')):
    rel = p.relative_to(src_dir)
    dst = dst_dir / rel
    if p.is_dir():
        dst.mkdir(parents=True, exist_ok=True)
        continue
    dst.parent.mkdir(parents=True, exist_ok=True)
    if p.suffix.lower() in ('.html', '.htm'):
        raw_text = p.read_text(encoding='utf-8')
        min_text = minify_html(raw_text)
        raw_bytes = raw_text.encode('utf-8')
        min_bytes = min_text.encode('utf-8')
        dst.write_bytes(min_bytes)
        total_before += len(raw_bytes)
        total_after += len(min_bytes)
        print(f"minified {rel}: {len(raw_bytes)} -> {len(min_bytes)} bytes")
    else:
        shutil.copy2(p, dst)
if total_before:
    print(f"static total: {total_before} -> {total_after} bytes ({100.0 * total_after / total_before:.1f}%)")
'@
& $py -c $minifyPy (Join-Path $Repo "tools\server\static") $StaticMin
if ($LASTEXITCODE -ne 0) { throw "Static UI minification failed." }

# Unused standard-library modules excluded to shrink the onefile binary
$excludeModules = @(
    "tkinter", "_tkinter", "turtle", "turtledemo", "idlelib",
    "unittest", "test", "doctest", "pydoc", "pydoc_data", "pdb", "bdb",
    "cmd", "code", "codeop", "trace", "tracemalloc", "cProfile", "profile",
    "pstats", "timeit", "tabnanny", "py_compile", "compileall",
    "multiprocessing", "_multiprocessing", "concurrent.futures.process",
    "decimal", "_decimal", "fractions", "statistics", "cmath",
    "bz2", "_bz2", "lzma", "_lzma", "tarfile", "zipfile",
    "xml", "pyexpat", "xmlrpc", "plistlib",
    "sqlite3", "_sqlite3", "dbm", "shelve",
    "asyncio", "curses", "venv", "ensurepip", "pip", "distutils", "lib2to3",
    "setuptools", "pkg_resources",
    "ftplib", "imaplib", "poplib", "smtplib", "telnetlib", "nntplib",
    "mailbox", "cgi", "cgitb", "difflib", "pickletools",
    "logging.handlers", "logging.config",
    "wmi", "_wmi"
)

$nuitkaArgs = @(
    "-m", "nuitka", "--onefile", "--assume-yes-for-downloads", "--remove-output", "--enable-plugin=pywebview",
    "--output-dir=$Dist", "--output-filename=Omok.exe",
    "--python-flag=no_docstrings", "--python-flag=no_asserts", "--python-flag=no_site",
    "--include-windows-runtime-dlls=yes",
    "--include-package=tools.server", "--include-package=tools.launcher", "--include-module=tools.renju_referee", "--include-module=tools.bridge", "--include-module=tools",
    "--include-data-dir=$StaticMin=tools/server/static",
    "--include-data-files=$Repo\tools\bridge.py=tools/bridge.py",
    "--include-data-files=$Repo\tools\review_calibration.json=tools/review_calibration.json",
    "--include-data-files=$Repo\tools\ladder_ratings.json=tools/ladder_ratings.json",
    "--include-data-files=$Repo\tools\launcher\omok.ico=omok.ico",
    "--include-data-files=$Repo\LICENSE=LICENSE",
    "--company-name=Omok", "--product-name=Omok",
    "--file-description=Omok 15x15 Renju Bot & Web Analysis Launcher",
    "--file-version=$WinVersion", "--product-version=$WinVersion"
)
foreach ($mod in $excludeModules) {
    $nuitkaArgs += "--nofollow-import-to=$mod"
}

# Optional Windows icon
if (-not $Icon) {
    foreach ($cand in "tools\launcher\omok.ico", "tools\launcher\icon.ico", "omok.ico") {
        $full = Join-Path $Repo $cand
        if (Test-Path $full) { $Icon = $full; break }
    }
}
if ($Icon -and (Test-Path $Icon)) {
    $nuitkaArgs += "--windows-icon-from-ico=$((Resolve-Path $Icon).Path)"
}

if (-not $Console) { $nuitkaArgs += "--windows-console-mode=attach" }
if (-not $NoBundle) {
    if (-not $Engine) {
        foreach ($c in "build\release\omok_bot.exe", "build\Release\omok_bot.exe", "omok_bot.exe") {
            if (Test-Path (Join-Path $Repo $c)) { $Engine = Join-Path $Repo $c; break }
        }
    }
    if (-not $Engine -or -not (Test-Path $Engine)) {
        throw "omok_bot.exe not found. Build it first (scripts\build.ps1 -Config Release), pass -Engine, or use -NoBundle."
    }
    $nuitkaArgs += "--include-data-files=$((Resolve-Path $Engine).Path)=omok_bot.exe"
}
$nuitkaArgs += (Join-Path $PSScriptRoot "main.py")

Push-Location $Repo
try { & $py @nuitkaArgs } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) { throw "Nuitka build failed (exit $LASTEXITCODE)." }
$exe = Join-Path $Dist "Omok.exe"
"{0}  {1:N2} MB ({2:N0} bytes)" -f $exe, ((Get-Item $exe).Length / 1MB), (Get-Item $exe).Length
