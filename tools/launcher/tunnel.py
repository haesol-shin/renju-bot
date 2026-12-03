"""Cloudflare Quick Tunnel manager for Omok desktop launcher & local server.

100% Python standard library.
- Downloads official cloudflared-windows-amd64.exe into %APPDATA%/Omok/bin/ with progress reporting.
- Verifies file size and Windows PE header (MZ + PE\\0\\0 + AMD64 machine).
- Runs `cloudflared tunnel --no-autoupdate --url http://127.0.0.1:<port>` and parses
  the `https://*.trycloudflare.com` URL from stderr.
- Binds cloudflared to a Windows Job Object (KILL_ON_JOB_CLOSE) so it always terminates
  when the parent launcher/server exits.
"""

from __future__ import annotations

import atexit
from collections import deque
import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import re
import struct
import subprocess
import threading
import time
from typing import Any, Callable, Optional, Sequence
import urllib.error
import urllib.request

CLOUDFLARED_DOWNLOAD_URL = (
    "https://github.com/cloudflare/cloudflared/releases/latest/download/cloudflared-windows-amd64.exe"
)
MIN_CLOUDFLARED_BYTES = 5 * 1024 * 1024  # 5 MiB (official binary is ~35-70 MiB)
MAX_CLOUDFLARED_BYTES = 256 * 1024 * 1024  # 256 MiB sanity cap
DOWNLOAD_CHUNK_BYTES = 256 * 1024
DEFAULT_STARTUP_TIMEOUT_S = 30.0
DEFAULT_DOWNLOAD_TIMEOUT_S = 60.0

_TRYCLOUDFLARE_URL_RE = re.compile(r"https://[A-Za-z0-9-]+\.trycloudflare\.com(?=\b|/|$)")

_FIREWALL_PATTERNS: tuple[re.Pattern[str], ...] = (
    re.compile(r"context deadline exceeded", re.IGNORECASE),
    re.compile(r"i/o timeout", re.IGNORECASE),
    re.compile(r"connection refused", re.IGNORECASE),
    re.compile(r"no such host", re.IGNORECASE),
    re.compile(r"network is unreachable", re.IGNORECASE),
    re.compile(r"host is unreachable", re.IGNORECASE),
    re.compile(r"dial (?:tcp|udp)", re.IGNORECASE),
    re.compile(r"failed to dial", re.IGNORECASE),
    re.compile(r"failed to sufficiently", re.IGNORECASE),
    re.compile(r"quic", re.IGNORECASE),
    re.compile(r"tls|x509|certificate", re.IGNORECASE),
    re.compile(r"proxyconnect|proxy", re.IGNORECASE),
    re.compile(r"unreachable|blocked|reset by peer|wsarecv|wsasend", re.IGNORECASE),
    re.compile(r"failed to request quick tunnel", re.IGNORECASE),
    re.compile(r"unable to establish connection", re.IGNORECASE),
)

TUNNEL_STATUS_LABELS: dict[str, str] = {
    "idle": "대기 중",
    "downloading": "다운로드 중",
    "starting": "터널 연결 중",
    "running": "공개 중",
    "stopping": "중지 중",
    "error": "오류",
}


def default_cloudflared_path() -> Path:
    """Return %APPDATA%/Omok/bin/cloudflared.exe."""
    base = os.environ.get("APPDATA") or str(Path.home() / "AppData" / "Roaming")
    return Path(base) / "Omok" / "bin" / "cloudflared.exe"


def parse_tunnel_url_from_line(line: str) -> Optional[str]:
    """Extract a https://*.trycloudflare.com URL from a single stderr line."""
    if not line:
        return None
    m = _TRYCLOUDFLARE_URL_RE.search(line)
    if not m:
        return None
    return m.group(0).rstrip("/")


def parse_tunnel_url_from_text(text: str) -> Optional[str]:
    """Extract the first https://*.trycloudflare.com URL from multi-line stderr text."""
    for line in (text or "").splitlines():
        found = parse_tunnel_url_from_line(line)
        if found:
            return found
    return None


def verify_pe_executable(
    path: Path,
    *,
    min_bytes: int = MIN_CLOUDFLARED_BYTES,
    max_bytes: int = MAX_CLOUDFLARED_BYTES,
    require_amd64: bool = True,
) -> tuple[bool, str]:
    """Verify file size and Windows PE header (MZ, PE\\0\\0, COFF machine)."""
    try:
        st = path.stat()
    except OSError as exc:
        return False, f"파일을 읽을 수 없습니다: {exc}"

    size = st.st_size
    if size < min_bytes:
        return False, f"파일 크기가 너무 작습니다 ({size:,} bytes < {min_bytes:,} bytes)."
    if size > max_bytes:
        return False, f"파일 크기가 허용 범위를 초과했습니다 ({size:,} bytes)."

    try:
        with open(path, "rb") as f:
            dos = f.read(64)
            if len(dos) < 64 or dos[:2] != b"MZ":
                return False, "유효한 Windows 실행 파일(MZ 헤더)이 아닙니다."
            e_lfanew = struct.unpack_from("<I", dos, 0x3C)[0]
            if e_lfanew < 0x40 or e_lfanew + 6 > size:
                return False, "PE 헤더 오프셋이 손상되었습니다."
            f.seek(e_lfanew)
            pe_hdr = f.read(6)
            if len(pe_hdr) < 6 or pe_hdr[:4] != b"PE\x00\x00":
                return False, "유효한 PE 시그니처(PE\\0\\0)가 아닙니다."
            machine = struct.unpack_from("<H", pe_hdr, 4)[0]
            if require_amd64 and machine != 0x8664:
                return False, f"64비트 Windows 실행 파일(AMD64)이 아닙니다 (machine=0x{machine:04x})."
            if not require_amd64 and machine not in (0x8664, 0x014C):
                return False, f"지원하지 않는 PE 아키텍처입니다 (machine=0x{machine:04x})."
    except OSError as exc:
        return False, f"PE 헤더 검사 중 오류가 발생했습니다: {exc}"

    return True, ""


def verify_cloudflared(path: Path) -> tuple[bool, str]:
    """Require an intact PE with a valid Authenticode signature from Cloudflare."""
    ok, reason = verify_pe_executable(path)
    if not ok:
        return False, reason
    if os.name != "nt":
        return False, "Authenticode 검증은 Windows에서만 가능합니다."
    powershell = Path(os.environ["SystemRoot"]) / "System32" / "WindowsPowerShell" / "v1.0" / "powershell.exe"
    script = (
        "$ErrorActionPreference = 'Stop'; "
        "$sig = Get-AuthenticodeSignature -LiteralPath $env:OMOK_CLOUDFLARED_FILE; "
        "if ($sig.Status -ne 'Valid') { exit 1 }; "
        "$sig.SignerCertificate.GetNameInfo('SimpleName', $false)"
    )
    # A PSModulePath inherited from PowerShell 7 stops Windows PowerShell 5.1 from
    # loading Microsoft.PowerShell.Security, so let it build its own default.
    env = {k: v for k, v in os.environ.items() if k.upper() != "PSMODULEPATH"}
    env["OMOK_CLOUDFLARED_FILE"] = str(path.resolve())
    try:
        result = subprocess.run(
            [str(powershell), "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", script],
            env=env,
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            creationflags=subprocess.CREATE_NO_WINDOW, timeout=15, check=False,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        return False, f"Authenticode 서명을 확인할 수 없습니다: {exc}"
    if result.returncode != 0 or result.stdout.strip() not in (b"Cloudflare, Inc.", b"Cloudflare Inc."):
        return False, "유효한 Cloudflare Authenticode 서명이 없습니다."
    return True, ""


def classify_tunnel_error(
    stderr_lines: Sequence[str],
    returncode: Optional[int],
    *,
    timed_out: bool = False,
) -> tuple[str, str]:
    """Classify a cloudflared failure into (error_code, Korean user message)."""
    joined = "\n".join(stderr_lines)
    if timed_out or any(p.search(joined) for p in _FIREWALL_PATTERNS):
        return (
            "firewall_blocked",
            "회사·학교 방화벽 또는 네트워크 보안 정책에 의해 Cloudflare 터널 연결이 차단된 것 같습니다. "
            "다른 네트워크(예: 모바일 핫스팟)에서 시도하거나 방화벽 설정을 확인해 주세요.",
        )
    code_note = f" (종료 코드: {returncode})" if returncode is not None else ""
    return (
        "start_failed",
        f"cloudflared 시작에 실패했습니다{code_note}. "
        "백신/보안 프로그램이 실행을 차단했는지 확인하거나 잠시 후 다시 시도해 주세요.",
    )


# ---------------------------------------------------------------------------
# Windows Job Object (KILL_ON_JOB_CLOSE)
# ---------------------------------------------------------------------------

if os.name == "nt":
    _JOB_OBJECT_EXTENDED_LIMIT_INFORMATION = 9
    _JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x00002000

    class _IO_COUNTERS(ctypes.Structure):
        _fields_ = [
            ("ReadOperationCount", ctypes.c_uint64),
            ("WriteOperationCount", ctypes.c_uint64),
            ("OtherOperationCount", ctypes.c_uint64),
            ("ReadTransferCount", ctypes.c_uint64),
            ("WriteTransferCount", ctypes.c_uint64),
            ("OtherTransferCount", ctypes.c_uint64),
        ]

    class _JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
        _fields_ = [
            ("PerProcessUserTimeLimit", ctypes.c_int64),
            ("PerJobUserTimeLimit", ctypes.c_int64),
            ("LimitFlags", ctypes.c_uint32),
            ("MinimumWorkingSetSize", ctypes.c_size_t),
            ("MaximumWorkingSetSize", ctypes.c_size_t),
            ("ActiveProcessLimit", ctypes.c_uint32),
            ("Affinity", ctypes.c_size_t),
            ("PriorityClass", ctypes.c_uint32),
            ("SchedulingClass", ctypes.c_uint32),
        ]

    class _JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
        _fields_ = [
            ("BasicLimitInformation", _JOBOBJECT_BASIC_LIMIT_INFORMATION),
            ("IoInfo", _IO_COUNTERS),
            ("ProcessMemoryLimit", ctypes.c_size_t),
            ("JobMemoryLimit", ctypes.c_size_t),
            ("PeakProcessMemoryUsed", ctypes.c_size_t),
            ("PeakJobMemoryUsed", ctypes.c_size_t),
        ]


class WindowsJobObject:
    """Windows Job Object configured with KILL_ON_JOB_CLOSE.

    Any child process assigned to this job is automatically terminated by the OS
    if the parent process exits or crashes.
    """

    def __init__(self) -> None:
        self._handle: Optional[int] = None
        if os.name != "nt":
            return
        try:
            k32 = ctypes.windll.kernel32
            k32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
            k32.CreateJobObjectW.restype = wintypes.HANDLE
            k32.SetInformationJobObject.argtypes = [
                wintypes.HANDLE,
                ctypes.c_int,
                ctypes.c_void_p,
                wintypes.DWORD,
            ]
            k32.SetInformationJobObject.restype = wintypes.BOOL
            k32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
            k32.AssignProcessToJobObject.restype = wintypes.BOOL
            k32.CloseHandle.argtypes = [wintypes.HANDLE]
            k32.CloseHandle.restype = wintypes.BOOL

            handle = k32.CreateJobObjectW(None, None)
            if not handle:
                return
            info = _JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
            info.BasicLimitInformation.LimitFlags = _JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
            ok = k32.SetInformationJobObject(
                handle,
                _JOB_OBJECT_EXTENDED_LIMIT_INFORMATION,
                ctypes.byref(info),
                ctypes.sizeof(info),
            )
            if not ok:
                k32.CloseHandle(handle)
                return
            self._handle = int(handle)
        except Exception:
            self._handle = None

    @property
    def active(self) -> bool:
        return self._handle is not None

    def assign_process(self, proc: subprocess.Popen[Any]) -> bool:
        if os.name != "nt" or self._handle is None:
            return False
        raw_handle = getattr(proc, "_handle", None)
        if not raw_handle:
            return False
        try:
            k32 = ctypes.windll.kernel32
            return bool(k32.AssignProcessToJobObject(wintypes.HANDLE(self._handle), wintypes.HANDLE(int(raw_handle))))
        except Exception:
            return False

    def close(self) -> None:
        if os.name != "nt" or self._handle is None:
            return
        handle = self._handle
        self._handle = None
        try:
            ctypes.windll.kernel32.CloseHandle(wintypes.HANDLE(handle))
        except Exception:
            pass


# ---------------------------------------------------------------------------
# Cloudflare Quick Tunnel Manager
# ---------------------------------------------------------------------------


class CloudflareTunnelManager:
    """Manages downloading and running Cloudflare Quick Tunnel (`trycloudflare.com`)."""

    def __init__(
        self,
        *,
        binary_path: Optional[Path] = None,
        download_url: str = CLOUDFLARED_DOWNLOAD_URL,
        startup_timeout_s: float = DEFAULT_STARTUP_TIMEOUT_S,
        download_timeout_s: float = DEFAULT_DOWNLOAD_TIMEOUT_S,
        command_factory: Optional[Callable[[Path, int], list[str]]] = None,
    ) -> None:
        self.binary_path = Path(binary_path) if binary_path is not None else default_cloudflared_path()
        self.download_url = download_url
        self.startup_timeout_s = startup_timeout_s
        self.download_timeout_s = download_timeout_s
        self._command_factory = command_factory

        self._lock = threading.RLock()
        self._status: str = "idle"
        self._public_url: str = ""
        self._message: str = "온라인 방 공개 터널이 꺼져 있습니다."
        self._error_code: str = ""
        self._error: str = ""
        self._download_bytes: int = 0
        self._download_total: int = 0
        self._download_percent: int = 0
        self._started_at: Optional[float] = None
        self._local_port: int = 0
        self._stderr_tail: deque[str] = deque(maxlen=40)

        self._proc: Optional[subprocess.Popen[str]] = None
        self._worker: Optional[threading.Thread] = None
        self._stop_event = threading.Event()
        self._job = WindowsJobObject()

        atexit.register(self.shutdown)

    def _is_busy_locked(self) -> bool:
        return self._status in ("downloading", "starting", "running", "stopping")

    def status(self) -> dict[str, Any]:
        with self._lock:
            return {
                "status": self._status,
                "status_label": TUNNEL_STATUS_LABELS.get(self._status, self._status),
                "running": self._status in ("downloading", "starting", "running"),
                "active": self._status == "running" and bool(self._public_url),
                "public_url": self._public_url,
                "message": self._message,
                "error_code": self._error_code,
                "error": self._error,
                "download_bytes": self._download_bytes,
                "download_total": self._download_total,
                "download_percent": self._download_percent,
                "binary_path": str(self.binary_path),
                "binary_exists": self.binary_path.is_file(),
                "started_at": round(self._started_at, 2) if self._started_at is not None else None,
            }

    def start(self, local_port: int) -> tuple[int, dict[str, Any]]:
        if local_port <= 0 or local_port > 65535:
            return 400, {"error": "유효한 로컬 서버 포트가 아닙니다."}

        with self._lock:
            if self._status in ("downloading", "starting", "running"):
                return 200, self.status()
            if self._status == "stopping":
                return 409, {"error": "터널을 중지하는 중입니다. 잠시 후 다시 시도해 주세요."}

            self._stop_event = threading.Event()
            self._status = "starting"
            self._public_url = ""
            self._error_code = ""
            self._error = ""
            self._download_bytes = 0
            self._download_total = 0
            self._download_percent = 0
            self._started_at = time.time()
            self._local_port = local_port
            self._stderr_tail.clear()
            self._message = "cloudflared 준비 중..."

            worker = threading.Thread(
                target=self._run_worker,
                args=(local_port, self._stop_event),
                name="cloudflare-quick-tunnel",
                daemon=True,
            )
            self._worker = worker
            worker.start()
            return 200, self.status()

    def stop(self) -> tuple[int, dict[str, Any]]:
        with self._lock:
            stop_ev = self._stop_event
            proc = self._proc
            worker = self._worker
            if self._status in ("downloading", "starting", "running"):
                self._status = "stopping"
                self._message = "터널을 중지하는 중..."
            stop_ev.set()

        self._terminate_proc(proc)
        if worker is not None and worker.is_alive() and worker is not threading.current_thread():
            worker.join(timeout=4.0)

        with self._lock:
            self._proc = None
            self._public_url = ""
            self._error_code = ""
            self._error = ""
            self._status = "idle"
            self._message = "온라인 방 공개 터널을 중지했습니다."
            return 200, self.status()

    def shutdown(self) -> None:
        """Force-terminate cloudflared and release resources on launcher/server exit."""
        with self._lock:
            stop_ev = self._stop_event
            proc = self._proc
            self._proc = None
            stop_ev.set()
        self._terminate_proc(proc)
        self._job.close()

    def _terminate_proc(self, proc: Optional[subprocess.Popen[str]]) -> None:
        if proc is None:
            return
        try:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    try:
                        proc.wait(timeout=2.0)
                    except subprocess.TimeoutExpired:
                        pass
        except OSError:
            pass
        for stream in (proc.stdin, proc.stdout, proc.stderr):
            if stream is not None:
                try:
                    stream.close()
                except OSError:
                    pass

    def _set_error(self, error_code: str, message: str) -> None:
        with self._lock:
            self._status = "error"
            self._public_url = ""
            self._error_code = error_code
            self._error = message
            self._message = message

    def _ensure_binary(self, stop_event: threading.Event) -> bool:
        """Verify cached cloudflared or try downloading a fresh signed copy."""
        if self.binary_path.is_file():
            ok, _reason = verify_cloudflared(self.binary_path)
            if ok:
                return True
            self._safe_unlink(self.binary_path)

        with self._lock:
            self._status = "downloading"
            self._download_bytes = 0
            self._download_total = 0
            self._download_percent = 0
            self._message = "cloudflared 다운로드 준비 중..."

        # Keep an .exe suffix so Authenticode uses the PE signature provider.
        tmp_path = self.binary_path.with_suffix(".download.exe")
        try:
            self.binary_path.parent.mkdir(parents=True, exist_ok=True)
        except OSError as exc:
            self._set_error(
                "download_failed",
                f"cloudflared 저장 폴더를 만들 수 없습니다: {exc}",
            )
            return False

        req = urllib.request.Request(
            self.download_url,
            headers={"User-Agent": "OmokLauncher/1.0 (+https://github.com/cloudflare/cloudflared)"},
        )
        download_ok = False
        try:
            with urllib.request.urlopen(req, timeout=self.download_timeout_s) as resp:
                raw_len = resp.headers.get("Content-Length")
                total = int(raw_len) if raw_len and raw_len.isdigit() else 0
                if total > MAX_CLOUDFLARED_BYTES:
                    self._set_error(
                        "verify_failed",
                        "다운로드 파일 크기가 비정상적으로 큽니다. 공식 릴리스 연결을 확인해 주세요.",
                    )
                    return False
                with self._lock:
                    self._download_total = total
                    self._message = "cloudflared 다운로드 중... (0%)"

                written = 0
                exceeded = False
                with open(tmp_path, "wb") as out:
                    while True:
                        if stop_event.is_set():
                            break
                        chunk = resp.read(DOWNLOAD_CHUNK_BYTES)
                        if not chunk:
                            break
                        out.write(chunk)
                        written += len(chunk)
                        if written > MAX_CLOUDFLARED_BYTES:
                            self._set_error(
                                "verify_failed",
                                "다운로드 파일 크기가 허용 한도를 초과했습니다.",
                            )
                            exceeded = True
                            break
                        pct = int(min(100, (written * 100) // total)) if total > 0 else 0
                        mb_done = written / (1024 * 1024)
                        with self._lock:
                            self._download_bytes = written
                            self._download_percent = pct
                            if total > 0:
                                mb_tot = total / (1024 * 1024)
                                self._message = (
                                    f"cloudflared 다운로드 중... ({pct}% · {mb_done:.1f}/{mb_tot:.1f} MB)"
                                )
                            else:
                                self._message = f"cloudflared 다운로드 중... ({mb_done:.1f} MB)"

                if stop_event.is_set() or exceeded:
                    return False

                if total > 0 and written != total:
                    self._set_error(
                        "download_failed",
                        "cloudflared 다운로드가 중간에 끊어졌습니다. 인터넷 연결을 확인한 뒤 다시 시도해 주세요.",
                    )
                    return False

                download_ok = True

        except (urllib.error.URLError, TimeoutError, OSError, ValueError) as exc:
            if stop_event.is_set():
                return False
            self._set_error(
                "download_failed",
                "cloudflared 다운로드에 실패했습니다. 인터넷 연결 또는 회사·학교 방화벽 설정을 확인한 뒤 다시 시도해 주세요. "
                f"({exc})",
            )
            return False
        finally:
            if not download_ok:
                self._safe_unlink(tmp_path)

        if stop_event.is_set():
            self._safe_unlink(tmp_path)
            return False

        ok, reason = verify_cloudflared(tmp_path)
        if not ok:
            self._safe_unlink(tmp_path)
            self._set_error(
                "verify_failed",
                f"다운로드한 cloudflared 파일 검증에 실패했습니다: {reason}",
            )
            return False

        try:
            os.replace(tmp_path, self.binary_path)
        except OSError as exc:
            self._safe_unlink(tmp_path)
            self._set_error(
                "download_failed",
                f"다운로드한 cloudflared 파일을 저장하지 못했습니다: {exc}",
            )
            return False

        with self._lock:
            self._download_percent = 100
        return True

    @staticmethod
    def _safe_unlink(path: Path) -> None:
        try:
            if path.exists():
                path.unlink()
        except OSError:
            pass

    def _build_command(self, local_port: int) -> list[str]:
        if self._command_factory is not None:
            return self._command_factory(self.binary_path, local_port)
        return [
            str(self.binary_path),
            "tunnel",
            "--no-autoupdate",
            "--protocol",
            "http2",
            "--url",
            f"http://127.0.0.1:{local_port}",
        ]

    def _run_worker(self, local_port: int, stop_event: threading.Event) -> None:
        if not self._ensure_binary(stop_event):
            return
        if stop_event.is_set():
            return

        with self._lock:
            self._status = "starting"
            self._message = "Cloudflare Quick Tunnel 연결 중..."

        cmd = self._build_command(local_port)
        creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0
        try:
            proc = subprocess.Popen(
                cmd,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
                text=True,
                encoding="utf-8",
                errors="replace",
                bufsize=1,
                creationflags=creationflags,
            )
        except OSError as exc:
            if not stop_event.is_set():
                self._set_error(
                    "start_failed",
                    "cloudflared 시작에 실패했습니다. 백신/보안 프로그램이 실행을 차단했는지 확인해 주세요. "
                    f"({exc})",
                )
            return

        self._job.assign_process(proc)
        with self._lock:
            self._proc = proc

        url_found = threading.Event()

        def _drain_stderr() -> None:
            assert proc.stderr is not None
            try:
                for raw_line in proc.stderr:
                    line = raw_line.strip()
                    if not line:
                        continue
                    with self._lock:
                        self._stderr_tail.append(line)
                    if not url_found.is_set():
                        found = parse_tunnel_url_from_line(line)
                        if found:
                            with self._lock:
                                if not stop_event.is_set():
                                    self._public_url = found
                                    self._status = "running"
                                    self._message = "온라인 방이 외부에 공개되었습니다."
                            url_found.set()
            except OSError:
                pass

        reader = threading.Thread(target=_drain_stderr, name="cloudflared-stderr", daemon=True)
        reader.start()

        deadline = time.monotonic() + self.startup_timeout_s
        while not stop_event.is_set() and not url_found.is_set():
            if proc.poll() is not None:
                break
            if time.monotonic() >= deadline:
                break
            time.sleep(0.1)

        if stop_event.is_set():
            self._terminate_proc(proc)
            return

        if not url_found.is_set():
            timed_out = proc.poll() is None
            self._terminate_proc(proc)
            reader.join(timeout=1.0)
            with self._lock:
                tail = list(self._stderr_tail)
                self._proc = None
            err_code, err_msg = classify_tunnel_error(tail, proc.returncode, timed_out=timed_out)
            self._set_error(err_code, err_msg)
            return

        # Keep monitoring the running tunnel until stopped or unexpected exit.
        while not stop_event.is_set():
            rc = proc.poll()
            if rc is not None:
                reader.join(timeout=1.0)
                with self._lock:
                    tail = list(self._stderr_tail)
                    self._proc = None
                if not stop_event.is_set():
                    err_code, err_msg = classify_tunnel_error(tail, rc, timed_out=False)
                    self._set_error(err_code, err_msg)
                return
            time.sleep(0.25)

        self._terminate_proc(proc)
