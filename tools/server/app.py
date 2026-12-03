#!/usr/bin/env python3
"""Web Analysis UI & Local/Remote Match Server (100% Python Standard Library).

Runs a multi-threaded HTTP server (`ThreadingHTTPServer`) providing:
- Single-file Web Analysis UI (`GET /`)
- 0-install Remote Bridge download (`GET /bridge.py`)
- Local bot auto-discovery (`GET /api/local-bots`)
- Match rooms for human_vs_bot, local_bot_vs_bot, and remote_bot_vs_bot
- HTTP Long Polling + turn_id-idempotent move submission for remote bridges
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import gzip
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
import hmac
import math
import os
import re
from pathlib import Path
import sys
import threading
import time
from typing import Any, Iterable, Optional
import urllib.parse
from weakref import WeakKeyDictionary

_SERVER_DIR = Path(__file__).resolve().parent
_TOOLS_DIR = _SERVER_DIR.parent
_REPO_ROOT = _TOOLS_DIR.parent
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tools.launcher.tunnel import CloudflareTunnelManager
from tools.renju_referee import MoveOutcome, RenjuBoard, in_bounds
from tools.server.engine import (
    DEFAULT_ROOM_IDLE_TIMEOUT_S,
    EmbeddedBridgeManager,
    MatchRoom,
    RoomManager,
    discover_local_bots,
    parse_strict_int,
)
from tools.server.experiments import EventError, ExperimentRegistry, valid_experiment_id
from tools.review import ReviewJobs


INDEX_HTML_PATH = _SERVER_DIR / "static" / "index.html"
BRIDGE_PY_PATH = _TOOLS_DIR / "bridge.py"
EXPERIMENTS_HTML_PATH = _SERVER_DIR / "static" / "experiments.html"
ICON_SVG_PATH = _SERVER_DIR / "static" / "omok.svg"
LICENSE_PATH = _REPO_ROOT / "LICENSE"
FONT_CONTENT_TYPES = {
    "/fonts/Pretendard-Regular.woff2": "font/woff2",
    "/fonts/Pretendard-SemiBold.woff2": "font/woff2",
    "/fonts/LICENSE": "text/plain; charset=utf-8",
}


def build_launcher_bat(origin: str, code: str) -> str:
    """Windows launcher for friends: drop the bot .exe on it, or double-click for the form.

    Both arguments are validated by the caller (strict host / room-code regexes).
    Uses goto labels + CRLF to avoid cmd.exe UTF-8 parenthesized-block parsing bugs.
    """
    lines = [
        "@echo off",
        "chcp 65001 >nul",
        'cd /d "%~dp0"',
        f"echo === 오목 원격 대전 런처 (방 코드: {code}) ===",
        "echo.",
        "echo [1/3] Python 확인 중...",
        "set PY=",
        "python --version >nul 2>&1 && set PY=python",
        "if not defined PY py -3 --version >nul 2>&1 && set PY=py -3",
        "if not defined PY goto no_python",
        "echo [2/3] 브리지(bridge.py) 다운로드 중...",
        f"curl.exe -fsS -o bridge.py {origin}/bridge.py",
        "if errorlevel 1 goto curl_fail",
        "echo [3/3] 방 연결 준비 완료!",
        'if "%~1"=="" goto run_ui',
        'if /i not "%~x1"==".exe" goto bad_ext',
        "echo 봇 파일: %~nx1 — 대국이 끝날 때까지 이 검은 창을 닫지 마세요!",
        f'%PY% bridge.py --server {origin} --room {code} --bot "%~1" --name "%~n1"',
        "goto done",
        ":run_ui",
        "echo 브라우저에 봇 선택 창이 열립니다. 대국이 끝날 때까지 이 검은 창을 닫지 마세요!",
        f"%PY% bridge.py --ui --server {origin} --room {code}",
        "goto done",
        ":no_python",
        "echo.",
        "echo [오류] Python 3가 설치되어 있지 않습니다.",
        "echo https://www.python.org/downloads/ 에서 설치 시 Add Python to PATH 를 체크해 주세요.",
        "goto done",
        ":curl_fail",
        "echo.",
        "echo [오류] 서버에서 bridge.py를 받지 못했습니다. 방장에게 서버/링크를 확인해 주세요.",
        "goto done",
        ":bad_ext",
        "echo.",
        "echo [오류] .exe 실행 파일만 드래그할 수 있습니다. (입력: %~nx1)",
        ":done",
        "echo.",
        "pause",
    ]
    return "\r\n".join(lines) + "\r\n"


HEARTBEAT_SNIPPET = (
    b"<script>fetch('/api/heartbeat',{cache:'no-store'}).catch(function(){});</script>"
)

_STATIC_CACHE_LOCK = threading.Lock()
_STATIC_CACHE: dict[tuple[Path, bool], tuple[int, int, bytes, bytes]] = {}


def _load_static_cached(path: Path, inject_heartbeat: bool = False) -> tuple[bytes, bytes]:
    """Read a static file and return (raw_bytes, gzip_bytes), cached by (path, mtime_ns, size)."""
    st = path.stat()
    key = (path, inject_heartbeat)
    with _STATIC_CACHE_LOCK:
        cached = _STATIC_CACHE.get(key)
        if cached is not None and cached[0] == st.st_mtime_ns and cached[1] == st.st_size:
            return cached[2], cached[3]
    raw = path.read_bytes()
    if inject_heartbeat:
        raw = raw.replace(b"</body>", HEARTBEAT_SNIPPET + b"</body>", 1)
    gz = gzip.compress(raw, compresslevel=6)
    with _STATIC_CACHE_LOCK:
        _STATIC_CACHE[key] = (st.st_mtime_ns, st.st_size, raw, gz)
    return raw, gz


MAX_JSON_REQUEST_BYTES = 2 * 1024 * 1024
MAX_BOT_UPLOAD_BYTES = 100 * 1024 * 1024  # 100 MiB
_UNSAFE_FILENAME_RE = re.compile(r'[<>:"/\\|?*\x00-\x1f]')
_WINDOWS_RESERVED_NAMES: frozenset[str] = frozenset({
    "CON", "PRN", "AUX", "NUL",
    *(f"COM{i}" for i in range(1, 10)),
    *(f"LPT{i}" for i in range(1, 10)),
})
DEFAULT_RATE_LIMIT_CAPACITY = 30.0
DEFAULT_RATE_LIMIT_REFILL = 5.0


class IPTokenBucketLimiter:
    """Thread-safe per-IP token bucket rate limiter to deter room-code brute forcing."""

    def __init__(
        self,
        capacity: float = DEFAULT_RATE_LIMIT_CAPACITY,
        refill_rate: float = DEFAULT_RATE_LIMIT_REFILL,
        *,
        max_buckets: int = 4096,
    ) -> None:
        self.capacity = max(1.0, float(capacity))
        self.refill_rate = max(0.01, float(refill_rate))
        self.max_buckets = max(64, int(max_buckets))
        self._lock = threading.Lock()
        # ip -> [tokens, last_ts]
        self._buckets: dict[str, list[float]] = {}

    def _prune_locked(self, now: float) -> None:
        if len(self._buckets) <= self.max_buckets:
            return
        stale_cutoff = now - max(60.0, (self.capacity / self.refill_rate) * 4.0)
        for key in [k for k, v in self._buckets.items() if v[1] < stale_cutoff]:
            del self._buckets[key]
        if len(self._buckets) > self.max_buckets:
            oldest = sorted(self._buckets.items(), key=lambda kv: kv[1][1])
            for key, _ in oldest[: len(self._buckets) - self.max_buckets]:
                del self._buckets[key]

    def allow(
        self,
        ip: str,
        *,
        cost: float = 1.0,
        now: Optional[float] = None,
    ) -> tuple[bool, float]:
        cur = time.monotonic() if now is None else now
        key = (ip or "unknown").strip() or "unknown"
        with self._lock:
            bucket = self._buckets.get(key)
            if bucket is None:
                tokens = self.capacity
            else:
                elapsed = max(0.0, cur - bucket[1])
                tokens = min(self.capacity, bucket[0] + elapsed * self.refill_rate)
            if tokens >= cost:
                self._buckets[key] = [tokens - cost, cur]
                self._prune_locked(cur)
                return True, 0.0
            self._buckets[key] = [tokens, cur]
            retry_after = max(0.1, (cost - tokens) / self.refill_rate)
            return False, retry_after

    def consume(self, ip: str, *, cost: float = 2.0, now: Optional[float] = None) -> None:
        """Deduct additional tokens (e.g. on 404 room-code probes) without going below 0."""
        cur = time.monotonic() if now is None else now
        key = (ip or "unknown").strip() or "unknown"
        with self._lock:
            bucket = self._buckets.get(key)
            if bucket is None:
                tokens = max(0.0, self.capacity - cost)
            else:
                elapsed = max(0.0, cur - bucket[1])
                tokens = min(self.capacity, bucket[0] + elapsed * self.refill_rate)
                tokens = max(0.0, tokens - cost)
            self._buckets[key] = [tokens, cur]
            self._prune_locked(cur)


def default_user_bots_dir() -> Path:
    """Return %APPDATA%/Omok/bots (user-uploaded custom bots directory)."""
    base = os.environ.get("APPDATA") or str(Path.home() / "AppData" / "Roaming")
    return Path(base) / "Omok" / "bots"


def default_exe_bots_dir() -> Path:
    """Return the bots/ directory next to the running executable or script."""
    argv0 = sys.argv[0] if sys.argv else __file__
    try:
        return Path(os.path.abspath(argv0)).parent / "bots"
    except OSError:
        return _REPO_ROOT / "bots"


def sanitize_bot_filename(raw_name: str) -> Optional[str]:
    """Sanitize an uploaded bot filename to a safe basename ending with .exe."""
    name = (raw_name or "").strip().replace("\\", "/")
    if "/" in name:
        name = name.rsplit("/", 1)[-1]
    name = name.strip()
    if not name or name in (".", "..") or len(name) > 120:
        return None
    if _UNSAFE_FILENAME_RE.search(name):
        return None
    if not name.lower().endswith(".exe"):
        return None
    stem = name[:-4].strip(" .")
    if not stem:
        return None
    base_device = stem.split(".", 1)[0].strip(" .").upper()
    if base_device in _WINDOWS_RESERVED_NAMES:
        return None
    return name


def resolve_review_engine(repo_root: Path) -> Path:
    """Resolve the local engine executable for ReviewJobs (dev build or staged Omok.exe)."""
    discovered = discover_local_bots(repo_root).get("executables") or []
    for entry in discovered:
        path = Path(entry["path"])
        if path.name.lower() in ("omok_bot.exe", "omok_bot") and path.is_file():
            return path
    staged = repo_root / "omok_bot.exe"
    if staged.is_file():
        return staged
    for entry in discovered:
        path = Path(entry["path"])
        if path.is_file():
            return path
    return repo_root / "build" / "release" / "omok_bot.exe"


@dataclass
class _LiveReviewPreference:
    enabled: bool = False
    generation: int = 0
    seq: int = -1


class OmokHTTPServer(ThreadingHTTPServer):
    """ThreadingHTTPServer holding shared RoomManager state."""

    # On Windows, SO_REUSEADDR allows silent port hijacking/double-binding where the oldest
    # process keeps receiving traffic. Disable it on Windows so busy ports raise OSError cleanly.
    allow_reuse_address = (os.name != "nt")
    daemon_threads = True

    def __init__(
        self,
        server_address: tuple[str, int],
        repo_root: Optional[Path] = None,
        quiet: bool = False,
        remote_only: bool = False,
        allowed_executables: Optional[Iterable[str | Path]] = None,
        trusted_executables: Optional[Iterable[str | Path]] = None,
        publish_token: Optional[str] = None,
        bots_upload_dir: Optional[Path] = None,
        extra_bot_dirs: Optional[Iterable[str | Path]] = None,
        room_idle_timeout_s: float = DEFAULT_ROOM_IDLE_TIMEOUT_S,
        rate_limit_capacity: float = DEFAULT_RATE_LIMIT_CAPACITY,
        rate_limit_refill: float = DEFAULT_RATE_LIMIT_REFILL,
        tunnel_manager: Optional[CloudflareTunnelManager] = None,
        pre_analyze: bool = False,
    ) -> None:
        self.repo_root = repo_root or _REPO_ROOT
        self.remote_only = bool(remote_only)
        self.publish_token = publish_token or None
        self.bots_upload_dir = (
            Path(bots_upload_dir) if bots_upload_dir is not None else default_user_bots_dir()
        )
        raw_dirs: list[Path] = [self.bots_upload_dir, default_exe_bots_dir()]
        for d in extra_bot_dirs or ():
            raw_dirs.append(Path(d))
        dedup_dirs: list[Path] = []
        seen_dirs: set[str] = set()
        for d in raw_dirs:
            try:
                key = os.path.normcase(os.path.abspath(str(d)))
            except OSError:
                continue
            if key not in seen_dirs:
                seen_dirs.add(key)
                dedup_dirs.append(d)
        self.extra_bot_dirs = dedup_dirs
        self.room_manager = RoomManager(
            repo_root=self.repo_root,
            remote_only=self.remote_only,
            allowed_executables=allowed_executables,
            trusted_executables=trusted_executables,
            room_idle_timeout_s=room_idle_timeout_s,
        )
        self.bridge_manager = EmbeddedBridgeManager(self.room_manager)
        self.tunnel_manager = (
            tunnel_manager if tunnel_manager is not None else CloudflareTunnelManager()
        )
        self.rate_limiter = IPTokenBucketLimiter(
            capacity=rate_limit_capacity,
            refill_rate=rate_limit_refill,
        )
        self.quiet = quiet
        # Set by the desktop launcher: hook(+1)/hook(-1) as a tab opens/closes its heartbeat
        # stream; also makes the index page open /api/heartbeat.
        self.heartbeat_hook: Optional[Any] = None
        self.experiments = ExperimentRegistry()
        self.reviews = ReviewJobs([str(resolve_review_engine(self.repo_root))])
        self.pre_analyze = pre_analyze and not self.remote_only
        self._live_review_lock = threading.Lock()
        self._live_review_prefs: WeakKeyDictionary[MatchRoom, _LiveReviewPreference] = WeakKeyDictionary()
        if not self.remote_only:
            self.sync_extra_local_bots()
        super().__init__(server_address, OmokRequestHandler)

    def sync_extra_local_bots(self) -> None:
        """Register any .exe files in extra bot directories (e.g. %APPDATA%/Omok/bots, exe/bots)."""
        if self.remote_only:
            return
        for bot_dir in self.extra_bot_dirs:
            try:
                if not bot_dir.is_dir():
                    continue
                for p in sorted(bot_dir.glob("*.exe")):
                    if p.is_file():
                        self.room_manager.register_local_executable(str(p))
            except OSError:
                continue

    def configure_live_review(self, room: MatchRoom, enabled: bool) -> int | None:
        if not self.pre_analyze or room.mode != "human_vs_bot":
            return None
        with self._live_review_lock:
            pref = self._live_review_prefs.setdefault(room, _LiveReviewPreference())
            if pref.enabled == enabled:
                return pref.generation
            pref.enabled = enabled
            return self._reset_live_review(room, pref)

    def _reset_live_review(self, room: MatchRoom, pref: _LiveReviewPreference) -> int:
        # Reject late snapshots from a move in flight when the user changes games.
        pref.generation += 1
        pref.seq = -1
        self.reviews.cancel_live(room.code)
        return pref.generation

    def begin_live_review_change(self, room: MatchRoom, *, reset: bool = False) -> int | None:
        if not self.pre_analyze or room.mode != "human_vs_bot":
            return None
        with self._live_review_lock:
            pref = self._live_review_prefs.get(room)
            if pref is None or not pref.enabled:
                return None
            return self._reset_live_review(room, pref) if reset else pref.generation

    def update_live_review(self, room: MatchRoom, generation: int | None, snapshot: dict) -> None:
        if generation is None:
            return
        with self._live_review_lock:
            pref = self._live_review_prefs[room]
            if not pref.enabled or generation != pref.generation or snapshot["seq"] <= pref.seq:
                return
            pref.seq = snapshot["seq"]
            game = snapshot["current_game"]
            if game is not None and snapshot["status"] != "stopped":
                self.reviews.preanalyze(room.code, [[m["row"], m["col"]] for m in game["moves"]])

    def shutdown_rooms(self) -> None:
        self.reviews.shutdown()
        self.tunnel_manager.shutdown()
        self.bridge_manager.shutdown()
        self.room_manager.shutdown_all()


class OmokRequestHandler(BaseHTTPRequestHandler):
    """REST + Long-Polling HTTP handler for Omok Match Server."""

    protocol_version = "HTTP/1.1"
    _pending_post_body_limit: int | None = None

    @property
    def omok_server(self) -> OmokHTTPServer:
        assert isinstance(self.server, OmokHTTPServer)
        return self.server

    def log_message(self, format: str, *args: Any) -> None:
        if not self.omok_server.quiet:
            super().log_message(format, *args)

    def _is_peer_loopback(self) -> bool:
        """Return True if the direct TCP peer socket is a loopback address."""
        host = str(self.client_address[0]) if self.client_address else ""
        try:
            addr = ipaddress.ip_address(host)
            if isinstance(addr, ipaddress.IPv6Address) and addr.ipv4_mapped is not None:
                return addr.ipv4_mapped.is_loopback
            return addr.is_loopback
        except ValueError:
            return host in ("127.0.0.1", "::1")

    def _is_direct_loopback_request(self) -> bool:
        """Return True only for direct (unproxied) loopback client connections."""
        for proxy_hdr in ("X-Forwarded-For", "Forwarded", "CF-Connecting-IP", "X-Real-IP"):
            if self.headers.get(proxy_hdr):
                return False
        return self._is_peer_loopback()

    def _client_ip(self) -> str:
        """Return effective client IP; trust proxy headers only from a local tunnel/proxy peer."""
        peer_ip = str(self.client_address[0]) if self.client_address else "unknown"
        if self._is_peer_loopback():
            cf_ip = (self.headers.get("CF-Connecting-IP") or "").strip()
            if cf_ip:
                return cf_ip
            xff = (self.headers.get("X-Forwarded-For") or "").strip()
            if xff:
                return xff.split(",", 1)[0].strip() or peer_ip
            xri = (self.headers.get("X-Real-IP") or "").strip()
            if xri:
                return xri
        return peer_ip

    def _check_local_csrf(self) -> Optional[str]:
        """Reject browser cross-site POSTs targeting local-only endpoints (Origin + Sec-Fetch-Site)."""
        sec_fetch_site = (self.headers.get("Sec-Fetch-Site") or "").strip().lower()
        if sec_fetch_site == "cross-site":
            return "Cross-site requests are blocked."
        origin = (self.headers.get("Origin") or "").strip()
        if origin:
            port = int(self.omok_server.server_address[1])
            allowed_origins = {
                f"http://127.0.0.1:{port}",
                f"http://localhost:{port}",
                f"http://[::1]:{port}",
            }
            if port == 80:
                allowed_origins.update({"http://127.0.0.1", "http://localhost", "http://[::1]"})
            if origin not in allowed_origins:
                return "Disallowed Origin header."
        return None

    def _has_content_type(self, expected_media_type: str) -> bool:
        raw_ct = (self.headers.get("Content-Type") or "").split(";", 1)[0].strip().lower()
        return raw_ct == expected_media_type

    def _check_public_rate_limit(self, cost: float = 1.0) -> bool:
        """Apply per-IP token bucket rate limiting for non-loopback/tunneled requests."""
        allowed, retry_after = self.omok_server.rate_limiter.allow(self._client_ip(), cost=cost)
        if not allowed:
            self.close_connection = True
            self._send_bytes(
                HTTPStatus.TOO_MANY_REQUESTS,
                json.dumps(
                    {"error": "요청이 너무 많습니다. 잠시 후 다시 시도해 주세요."},
                    ensure_ascii=False,
                ).encode("utf-8"),
                "application/json; charset=utf-8",
                extra_headers={
                    "Retry-After": str(max(1, int(math.ceil(retry_after)))),
                    "Connection": "close",
                },
            )
            return False
        return True

    def _publish_allowed(self) -> bool:
        """Loopback-only; with --remote-only a matching X-Publish-Token is also mandatory."""
        if not self._is_direct_loopback_request():
            return False
        token = self.omok_server.publish_token
        if token is None:
            return not self.omok_server.remote_only
        supplied = self.headers.get("X-Publish-Token") or ""
        return hmac.compare_digest(supplied.encode("utf-8"), token.encode("utf-8"))

    def _serve_heartbeat(self) -> None:
        """Hold the connection open while the browser tab lives; hook(+1)/hook(-1) bracket it."""
        import time

        hook = self.omok_server.heartbeat_hook
        if hook is None:
            self._send_json(HTTPStatus.OK, {"ok": True})
            return
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "close")
        self.end_headers()
        self.close_connection = True
        hook(1)
        try:
            while True:
                self.wfile.write(b".")
                self.wfile.flush()
                time.sleep(2.0)
        except OSError:
            pass
        finally:
            hook(-1)

    def _discard_unread_post_body(self) -> None:
        limit = self._pending_post_body_limit
        self._pending_post_body_limit = None
        if limit is None:
            return
        try:
            remaining = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            remaining = -1
        if not 0 <= remaining <= limit:
            self.close_connection = True
            return
        if remaining == 0:
            return

        # A client may send headers and body separately. Drain bounded chunks
        # before replying so closing the socket does not discard the response.
        # Cap total drain time so an error cannot wait on a stalled upload.
        timeout = self.connection.gettimeout()
        deadline = time.monotonic() + 1.0
        try:
            while remaining:
                left = deadline - time.monotonic()
                if left <= 0:
                    break
                self.connection.settimeout(left)
                chunk = self.rfile.read1(min(remaining, 64 * 1024))
                if not chunk:
                    break
                remaining -= len(chunk)
        except TimeoutError:
            pass
        finally:
            self.connection.settimeout(timeout)
        if remaining:
            self.close_connection = True

    def _send_bytes(
        self,
        status: int,
        data: bytes,
        content_type: str,
        extra_headers: Optional[dict[str, str]] = None,
    ) -> None:
        if status >= HTTPStatus.BAD_REQUEST:
            self._discard_unread_post_body()
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, OSError):
            pass

    def _accepts_gzip(self) -> bool:
        ae = self.headers.get("Accept-Encoding") or ""
        for part in ae.split(","):
            item = part.strip().lower()
            if not item:
                continue
            coding, *params = [p.strip() for p in item.split(";")]
            if coding != "gzip":
                continue
            for param in params:
                if param.startswith("q="):
                    try:
                        if float(param[2:]) <= 0.0:
                            return False
                    except ValueError:
                        return False
            return True
        return False

    def _send_static_file(
        self,
        path: Path,
        content_type: str,
        *,
        inject_heartbeat: bool = False,
        extra_headers: Optional[dict[str, str]] = None,
    ) -> None:
        raw, gz = _load_static_cached(path, inject_heartbeat=inject_heartbeat)
        headers = dict(extra_headers or {})
        headers["Vary"] = "Accept-Encoding"
        if self._accepts_gzip():
            headers["Content-Encoding"] = "gzip"
            self._send_bytes(HTTPStatus.OK, gz, content_type, extra_headers=headers)
        else:
            self._send_bytes(HTTPStatus.OK, raw, content_type, extra_headers=headers)

    def _send_json(self, status: int, payload: Any) -> None:
        raw = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self._send_bytes(status, raw, "application/json; charset=utf-8")

    def _read_json_body(self) -> tuple[Optional[dict[str, Any]], Optional[str]]:
        raw_len = self.headers.get("Content-Length")
        if not raw_len:
            self._pending_post_body_limit = None
            return {}, None
        try:
            length = int(raw_len)
        except ValueError:
            return None, "Invalid Content-Length header."
        if length < 0 or length > MAX_JSON_REQUEST_BYTES:
            return None, "Request body too large."
        self._pending_post_body_limit = None
        if length == 0:
            return {}, None
        raw = self.rfile.read(length).decode("utf-8", errors="replace")
        try:
            parsed = json.loads(raw)
        except json.JSONDecodeError as exc:
            return None, f"Invalid JSON body: {exc}"
        if not isinstance(parsed, dict):
            return None, "JSON body must be an object."
        return parsed, None

    def _parse_room_path(self, path: str) -> Optional[tuple[str, str]]:
        """Parse /api/rooms/<code>[/<action>] -> (code, action)."""
        prefix = "/api/rooms/"
        if not path.startswith(prefix):
            return None
        rest = path[len(prefix) :].strip("/")
        if not rest:
            return None
        parts = rest.split("/")
        code = urllib.parse.unquote(parts[0]).strip().upper()
        action = parts[1] if len(parts) > 1 else ""
        if len(parts) > 2:
            return None
        return code, action

    def do_GET(self) -> None:
        parsed = urllib.parse.urlsplit(self.path)
        path = parsed.path
        qs = urllib.parse.parse_qs(parsed.query)
        is_local = self._is_direct_loopback_request()

        if not is_local and not self._check_public_rate_limit():
            return

        if path == "/license":
            self._send_static_file(LICENSE_PATH, "text/plain; charset=utf-8")
            return

        if path in FONT_CONTENT_TYPES:
            self._send_static_file(
                INDEX_HTML_PATH.parent / path[1:],
                FONT_CONTENT_TYPES[path],
                extra_headers={"Cache-Control": "max-age=86400"},
            )
            return

        if path.startswith("/api/review/"):
            if self.omok_server.remote_only or not is_local:
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "복기는 로컬 요청만 허용됩니다."})
                return
            job = self.omok_server.reviews.get(path[len("/api/review/"):])
            self._send_json(HTTPStatus.OK if job else HTTPStatus.NOT_FOUND, job or {"error": "Review not found."})
            return

        launch = re.fullmatch(r"/launch/([A-Za-z0-9]{4,6})\.bat", path)
        if launch:
            host = self.headers.get("Host") or ""
            if not re.fullmatch(r"[A-Za-z0-9.-]{1,253}(:\d{1,5})?", host):
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": "Invalid Host header."})
                return
            is_https = (
                self.headers.get("X-Forwarded-Proto") == "https"
                or host.endswith(".ts.net")
                or host.endswith(".trycloudflare.com")
                or bool(self.headers.get("CF-Connecting-IP"))
            )
            scheme = "https" if is_https else "http"
            self._send_bytes(
                HTTPStatus.OK,
                build_launcher_bat(f"{scheme}://{host}", launch.group(1).upper()).encode("utf-8"),
                "application/octet-stream",
                extra_headers={"Content-Disposition": f'attachment; filename="omok-join-{launch.group(1).upper()}.bat"'},
            )
            return

        if path == "/api/heartbeat":
            if not is_local:
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "로컬 실행 환경에서만 사용할 수 있습니다."})
                return
            self._serve_heartbeat()
            return

        if path == "/experiments":
            if not is_local:
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "외부 공개 모드에서는 실험 대시보드에 접근할 수 없습니다."})
                return
            if not EXPERIMENTS_HTML_PATH.is_file():
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "experiments.html not found"})
                return
            self._send_static_file(EXPERIMENTS_HTML_PATH, "text/html; charset=utf-8")
            return

        if path == "/api/experiments":
            if not is_local:
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "외부 공개 모드에서는 실험 API에 접근할 수 없습니다."})
                return
            self._send_json(HTTPStatus.OK, {"experiments": self.omok_server.experiments.list()})
            return

        if path.startswith("/api/experiments/"):
            if not is_local:
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "외부 공개 모드에서는 실험 API에 접근할 수 없습니다."})
                return
            exp_id = urllib.parse.unquote(path[len("/api/experiments/") :]).strip("/")
            exp = self.omok_server.experiments.get(exp_id) if valid_experiment_id(exp_id) else None
            if exp is None:
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "Experiment not found."})
                return
            self._send_json(HTTPStatus.OK, exp)
            return

        if path == "/omok.svg" and ICON_SVG_PATH.is_file():
            self._send_static_file(ICON_SVG_PATH, "image/svg+xml", extra_headers={"Cache-Control": "max-age=86400"})
            return

        if path == "/" or path == "/index.html" or path.startswith("/join/"):
            if not INDEX_HTML_PATH.is_file():
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "index.html not found"})
                return
            self._send_static_file(
                INDEX_HTML_PATH,
                "text/html; charset=utf-8",
                inject_heartbeat=(is_local and self.omok_server.heartbeat_hook is not None),
            )
            return

        if path == "/bridge.py":
            if not BRIDGE_PY_PATH.is_file():
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "bridge.py not found"})
                return
            self._send_static_file(
                BRIDGE_PY_PATH,
                "text/x-python; charset=utf-8",
                extra_headers={"Content-Disposition": 'attachment; filename="bridge.py"'},
            )
            return

        if path == "/api/local-bots":
            if not is_local:
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "외부 공개 접속에서는 로컬 봇 목록 및 경로 정보를 조회할 수 없습니다."},
                )
                return
            local_allowed = not self.omok_server.remote_only
            if local_allowed:
                self.omok_server.sync_extra_local_bots()
            info = self.omok_server.room_manager.list_local_bots()
            if not local_allowed:
                info["executables"] = []
            else:
                info["bots_dir"] = str(self.omok_server.bots_upload_dir)
                info["bot_search_dirs"] = [str(d) for d in self.omok_server.extra_bot_dirs]
            info["remote_only"] = self.omok_server.remote_only
            info["embedded_bridge"] = local_allowed
            info["adaptive"] = self.omok_server.room_manager.get_adaptive_state()
            self._send_json(HTTPStatus.OK, info)
            return

        if path == "/api/adaptive":
            if self.omok_server.remote_only or not is_local:
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "로컬 실행 모드에서만 적응형 난이도 상태를 조회할 수 있습니다."},
                )
                return
            self._send_json(HTTPStatus.OK, self.omok_server.room_manager.get_adaptive_state())
            return

        if path == "/api/bridge/status":
            if self.omok_server.remote_only or not is_local:
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "로컬 실행 모드에서만 원격 참가 브리지 상태를 조회할 수 있습니다."},
                )
                return
            self._send_json(HTTPStatus.OK, self.omok_server.bridge_manager.status())
            return

        if path == "/api/tunnel/status":
            if self.omok_server.remote_only or not is_local:
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "로컬 실행 모드에서만 공개 터널 상태를 조회할 수 있습니다."},
                )
                return
            self._send_json(HTTPStatus.OK, self.omok_server.tunnel_manager.status())
            return

        round_route = re.fullmatch(r"/api/rooms/([A-Za-z0-9]{4,6})/rounds/(\d{1,3})", path)
        if round_route:
            room = self.omok_server.room_manager.get_room(round_route.group(1).upper())
            if room is None:
                if not is_local:
                    self.omok_server.rate_limiter.consume(self._client_ip(), cost=2.0)
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "Round not found."})
                return
            if not is_local and room.mode != "remote_bot_vs_bot":
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "원격 대국 방만 외부에서 조회할 수 있습니다."})
                return
            detail = room.round_detail(int(round_route.group(2)))
            if detail is None:
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "Round not found."})
                return
            self._send_json(HTTPStatus.OK, detail)
            return

        room_route = self._parse_room_path(path)
        if room_route is not None:
            code, action = room_route
            room = self.omok_server.room_manager.get_room(code)
            if room is None:
                if not is_local:
                    self.omok_server.rate_limiter.consume(self._client_ip(), cost=2.0)
                self._send_json(HTTPStatus.NOT_FOUND, {"error": f"Room {code!r} not found."})
                return
            if not is_local and room.mode != "remote_bot_vs_bot":
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "원격 대국 방만 외부에서 조회할 수 있습니다."})
                return

            if action == "":
                self._send_json(HTTPStatus.OK, room.snapshot())
                return

            if action == "poll":
                slot = (qs.get("slot") or [""])[0]
                token = (qs.get("token") or [""])[0]
                try:
                    after_seq = parse_strict_int(
                        (qs.get("after_seq") or ["0"])[0],
                        "after_seq",
                        min_value=0,
                    )
                except ValueError as exc:
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
                    return
                try:
                    timeout_s = float((qs.get("timeout") or ["15.0"])[0])
                except ValueError:
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": "Invalid timeout."})
                    return
                if not math.isfinite(timeout_s):
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": "timeout must be finite."})
                    return
                timeout_s = max(0.1, min(20.0, timeout_s))
                status, payload = room.poll_remote(slot, token, after_seq, timeout_s=timeout_s)
                self._send_json(status, payload)
                return

        self._send_json(HTTPStatus.NOT_FOUND, {"error": f"Not found: {path}"})

    def _handle_upload_local_bot(self, qs: dict[str, list[str]]) -> None:
        if self.omok_server.remote_only or not self._is_direct_loopback_request():
            self.close_connection = True
            self._send_bytes(
                HTTPStatus.FORBIDDEN,
                json.dumps(
                    {"error": "로컬 실행 모드에서만 봇 파일을 업로드할 수 있습니다."},
                    ensure_ascii=False,
                ).encode("utf-8"),
                "application/json; charset=utf-8",
                extra_headers={"Connection": "close"},
            )
            return

        csrf_err = self._check_local_csrf()
        if csrf_err is not None:
            self._send_json(HTTPStatus.FORBIDDEN, {"error": csrf_err})
            return

        if not self._has_content_type("application/octet-stream"):
            self._send_json(
                HTTPStatus.UNSUPPORTED_MEDIA_TYPE,
                {"error": "Content-Type must be application/octet-stream."},
            )
            return

        raw_name = (qs.get("filename") or [""])[0] or (self.headers.get("X-Filename") or "")
        raw_name = urllib.parse.unquote(raw_name)
        safe_name = sanitize_bot_filename(raw_name)
        if not safe_name:
            self._send_json(
                HTTPStatus.BAD_REQUEST,
                {"error": "올바른 .exe 실행 파일만 업로드할 수 있습니다."},
            )
            return

        raw_len = self.headers.get("Content-Length")
        if not raw_len:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "업로드 파일 크기(Content-Length)가 없습니다."})
            return
        try:
            length = int(raw_len)
        except ValueError:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "올바르지 않은 Content-Length 헤더입니다."})
            return
        if length <= 0:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "비어 있는 파일은 업로드할 수 없습니다."})
            return
        if length > MAX_BOT_UPLOAD_BYTES:
            self._send_json(
                HTTPStatus.REQUEST_ENTITY_TOO_LARGE,
                {"error": "파일 크기가 너무 큽니다 (최대 100MB)."},
            )
            return

        self._pending_post_body_limit = None
        data = self.rfile.read(length)
        if len(data) != length:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "파일 전송이 중간에 끊어졌습니다."})
            return

        dest_dir = self.omok_server.bots_upload_dir
        try:
            dest_dir.mkdir(parents=True, exist_ok=True)
            dest_path = dest_dir / safe_name
            dest_path.write_bytes(data)
        except OSError as exc:
            self._send_json(
                HTTPStatus.INTERNAL_SERVER_ERROR,
                {"error": f"봇 파일 저장에 실패했습니다: {exc}"},
            )
            return

        entry = self.omok_server.room_manager.register_local_executable(str(dest_path))
        if entry is None:
            self._send_json(
                HTTPStatus.INTERNAL_SERVER_ERROR,
                {"error": "저장된 봇 파일을 등록하지 못했습니다."},
            )
            return
        self._send_json(
            HTTPStatus.OK,
            {
                "uploaded": True,
                "cancelled": False,
                "label": f"bots/{safe_name}",
                "path": entry["path"],
                "exists": True,
                "bots_dir": str(dest_dir),
            },
        )

    def do_POST(self) -> None:
        parsed = urllib.parse.urlsplit(self.path)
        path = parsed.path
        self._pending_post_body_limit = (
            MAX_BOT_UPLOAD_BYTES if path == "/api/upload-local-bot" else MAX_JSON_REQUEST_BYTES
        )
        qs = urllib.parse.parse_qs(parsed.query)
        is_local = self._is_direct_loopback_request()

        if not is_local and not self._check_public_rate_limit():
            return

        if path == "/api/upload-local-bot":
            self._handle_upload_local_bot(qs)
            return

        if is_local:
            csrf_err = self._check_local_csrf()
            if csrf_err is not None:
                self._send_json(HTTPStatus.FORBIDDEN, {"error": csrf_err})
                return

        if not self._has_content_type("application/json"):
            self._send_json(
                HTTPStatus.UNSUPPORTED_MEDIA_TYPE,
                {"error": "Content-Type must be application/json."},
            )
            return

        body, err = self._read_json_body()
        if err is not None or body is None:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": err or "Bad request"})
            return

        if path == "/api/adaptive":
            if self.omok_server.remote_only or not is_local:
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "로컬 실행 모드에서만 적응형 난이도 설정을 변경할 수 있습니다."},
                )
                return
            reset = bool(body.get("reset", False))
            strength_val: Optional[int] = None
            rating_val: Optional[float] = None
            try:
                if "strength" in body and body["strength"] is not None:
                    strength_val = parse_strict_int(
                        body["strength"], "strength", min_value=0, max_value=100
                    )
                if "rating" in body and body["rating"] is not None:
                    if isinstance(body["rating"], bool):
                        raise ValueError("rating must be a number.")
                    rating_val = float(body["rating"])
                    if not math.isfinite(rating_val):
                        raise ValueError("rating must be finite.")
            except (TypeError, ValueError) as exc:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
                return
            updated = self.omok_server.room_manager.update_adaptive_state(
                strength=strength_val, rating=rating_val, reset=reset
            )
            self._send_json(HTTPStatus.OK, updated)
            return

        if path == "/api/review":
            if self.omok_server.remote_only or not is_local:
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "복기는 로컬 요청만 허용됩니다."})
                return
            try:
                job = self.omok_server.reviews.start(body.get("moves"))
            except ValueError as exc:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
                return
            except RuntimeError as exc:
                self._send_json(HTTPStatus.CONFLICT, {"error": str(exc)})
                return
            self._send_json(HTTPStatus.ACCEPTED, job)
            return

        if path.startswith("/api/experiments/") and path.endswith("/events"):
            if not self._publish_allowed():
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "Experiment publishing not permitted."})
                return
            exp_id = urllib.parse.unquote(path[len("/api/experiments/") : -len("/events")]).strip("/")
            try:
                payload = self.omok_server.experiments.publish(exp_id, body)
            except EventError as exc:
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
                return
            self._send_json(HTTPStatus.OK, payload)
            return

        if path in ("/api/pick-local-bot", "/api/register-local-bot"):
            if self.omok_server.remote_only or not is_local:
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "로컬 실행 모드에서만 내 봇을 연결할 수 있습니다."},
                )
                return
            chosen = str(body.get("path") or "").strip()
            if not chosen:
                self._send_json(
                    HTTPStatus.BAD_REQUEST,
                    {"error": "브라우저에서 .exe 파일을 선택해 업로드하거나 경로를 직접 입력해 주세요."},
                )
                return
            entry = self.omok_server.room_manager.register_local_executable(chosen)
            if entry is None:
                self._send_json(
                    HTTPStatus.BAD_REQUEST,
                    {"error": "지정한 경로에서 실행 파일을 찾을 수 없습니다."},
                )
                return
            self._send_json(HTTPStatus.OK, {"cancelled": False, **entry})
            return

        if path == "/api/bridge/start":
            status, payload = self.omok_server.bridge_manager.start(
                body,
                is_local_client=is_local,
            )
            self._send_json(status, payload)
            return

        if path == "/api/bridge/stop":
            status, payload = self.omok_server.bridge_manager.stop(
                is_local_client=is_local,
            )
            self._send_json(status, payload)
            return

        if path == "/api/tunnel/start":
            if self.omok_server.remote_only or not is_local:
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "로컬 실행 모드에서만 공개 터널을 시작할 수 있습니다."},
                )
                return
            port = int(self.omok_server.server_address[1])
            status, payload = self.omok_server.tunnel_manager.start(port)
            self._send_json(status, payload)
            return

        if path == "/api/tunnel/stop":
            if self.omok_server.remote_only or not is_local:
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "로컬 실행 모드에서만 공개 터널을 중지할 수 있습니다."},
                )
                return
            status, payload = self.omok_server.tunnel_manager.stop()
            self._send_json(status, payload)
            return

        if path == "/api/rooms":
            if not is_local and not self.omok_server.remote_only:
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "외부 공개 접속에서는 새 방을 만들 수 없습니다. 방장에게 전달받은 방 코드로 참가해 주세요."},
                )
                return
            if (not self.omok_server.remote_only) and is_local:
                self.omok_server.sync_extra_local_bots()
            status, payload = self.omok_server.room_manager.create_room(
                body,
                is_local_client=is_local,
            )
            self._configure_new_room_review(status, payload, body)
            self._send_json(status, payload)
            return

        if path == "/api/forbidden":
            raw_moves = body.get("moves") or []
            if not isinstance(raw_moves, list):
                self._send_json(HTTPStatus.BAD_REQUEST, {"error": "moves must be a list."})
                return
            if len(raw_moves) > 225:
                self._send_json(
                    HTTPStatus.BAD_REQUEST,
                    {"error": "moves must contain at most 225 entries."},
                )
                return
            board = RenjuBoard()
            for item in raw_moves:
                if not isinstance(item, (list, tuple)) or len(item) != 2:
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": f"Invalid move entry: {item!r}"})
                    return
                try:
                    r = parse_strict_int(item[0], "row")
                    c = parse_strict_int(item[1], "col")
                except ValueError as exc:
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
                    return
                if not in_bounds(r, c):
                    continue
                res = board.play(r, c)
                if res.outcome != MoveOutcome.ONGOING:
                    break
            fmap = board.list_forbidden_map()
            self._send_json(
                HTTPStatus.OK,
                {
                    "forbidden_points": [[r, c] for (r, c) in sorted(fmap.keys())],
                    "forbidden_map": {f"{r},{c}": ft.value for (r, c), ft in fmap.items()},
                },
            )
            return

        room_route = self._parse_room_path(path)
        if room_route is not None:
            code, action = room_route

            if action == "branch-human":
                status, payload = self.omok_server.room_manager.branch_human(
                    code,
                    body,
                    is_local_client=is_local,
                )
                self._configure_new_room_review(status, payload, body)
                self._send_json(status, payload)
                return

            if not is_local and action in ("human-move", "undo"):
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "외부 공개 접속에서는 로컬 사람 대국 조작 API를 호출할 수 없습니다."},
                )
                return

            if not is_local and not self.omok_server.remote_only and action in ("start", "stop"):
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "방장(로컬 호스트)만 대국을 시작하거나 중단할 수 있습니다."},
                )
                return

            room = self.omok_server.room_manager.get_room(code)
            if room is None:
                if not is_local:
                    self.omok_server.rate_limiter.consume(self._client_ip(), cost=2.0)
                self._send_json(HTTPStatus.NOT_FOUND, {"error": f"Room {code!r} not found."})
                return

            if not is_local and room.mode != "remote_bot_vs_bot":
                self._send_json(
                    HTTPStatus.FORBIDDEN,
                    {"error": "원격 대국 방만 외부에서 조작할 수 있습니다."},
                )
                return

            if action in ("start", "stop") and not room.accepts_owner_token(body.get("owner_token")):
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "방장만 대국을 시작하거나 중단할 수 있습니다."})
                return

            if action == "auto-analysis":
                if not is_local or room.mode != "human_vs_bot":
                    self._send_json(HTTPStatus.FORBIDDEN, {"error": "이 대국에서는 자동 분석을 설정할 수 없습니다."})
                    return
                enabled = body.get("enabled")
                if type(enabled) is not bool:
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": "enabled must be a boolean."})
                    return
                generation = self.omok_server.configure_live_review(room, enabled)
                if enabled and generation is not None:
                    self.omok_server.update_live_review(room, generation, room.snapshot())
                self._send_json(HTTPStatus.OK, {"enabled": enabled and generation is not None})
                return

            if action == "start":
                generation = self.omok_server.begin_live_review_change(room, reset=True)
                status, payload = room.start(body or None)
                if status == HTTPStatus.OK:
                    self.omok_server.update_live_review(room, generation, payload)
                self._send_json(status, payload)
                return

            if action == "leave":
                status, payload = room.leave_remote(str(body.get("token") or ""))
                self._send_json(status, payload)
                return

            if action == "stop":
                self.omok_server.begin_live_review_change(room, reset=True)
                self._send_json(HTTPStatus.OK, room.stop())
                return

            if action == "human-move":
                if "row" not in body or "col" not in body:
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": "Missing integer row/col."})
                    return
                try:
                    row = parse_strict_int(body["row"], "row")
                    col = parse_strict_int(body["col"], "col")
                except ValueError as exc:
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
                    return
                generation = self.omok_server.begin_live_review_change(room)
                status, payload = room.play_human_move(row, col)
                if status == HTTPStatus.OK:
                    self.omok_server.update_live_review(room, generation, payload)
                self._send_json(status, payload)
                return

            if action == "undo":
                self.omok_server.begin_live_review_change(room, reset=True)
                status, payload = room.undo_human_move()
                self._send_json(status, payload)
                return

            if action == "join":
                name = str(body.get("name") or "")[:64]
                slot = body.get("slot")
                if slot is not None and not isinstance(slot, str):
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": "slot must be a string ('A' or 'B')."})
                    return
                status, payload = room.join_remote(name, slot if slot else None)
                self._send_json(status, payload)
                return

            if action == "move":
                status, payload = room.submit_remote_move(body)
                self._send_json(status, payload)
                return

        self._send_json(HTTPStatus.NOT_FOUND, {"error": f"Not found: {path}"})

    def _configure_new_room_review(self, status: int, payload: dict, body: dict) -> None:
        if (status != HTTPStatus.CREATED or not self.omok_server.pre_analyze or
                body.get("auto_analyze") is not True or payload["room"]["mode"] != "human_vs_bot"):
            return
        room = self.omok_server.room_manager.get_room(payload["code"])
        if room is not None:
            generation = self.omok_server.configure_live_review(room, enabled=True)
            self.omok_server.update_live_review(room, generation, payload["room"])


def create_server(
    host: str = "127.0.0.1",
    port: int = 8000,
    repo_root: Optional[Path] = None,
    quiet: bool = False,
    remote_only: bool = False,
    allowed_executables: Optional[Iterable[str | Path]] = None,
    trusted_executables: Optional[Iterable[str | Path]] = None,
    publish_token: Optional[str] = None,
    bots_upload_dir: Optional[Path] = None,
    extra_bot_dirs: Optional[Iterable[str | Path]] = None,
    room_idle_timeout_s: float = DEFAULT_ROOM_IDLE_TIMEOUT_S,
    rate_limit_capacity: float = DEFAULT_RATE_LIMIT_CAPACITY,
    rate_limit_refill: float = DEFAULT_RATE_LIMIT_REFILL,
    tunnel_manager: Optional[CloudflareTunnelManager] = None,
    pre_analyze: bool = False,
) -> OmokHTTPServer:
    """Create a configured OmokHTTPServer instance."""
    return OmokHTTPServer(
        (host, port),
        repo_root=repo_root,
        quiet=quiet,
        remote_only=remote_only,
        allowed_executables=allowed_executables,
        trusted_executables=trusted_executables,
        publish_token=publish_token,
        bots_upload_dir=bots_upload_dir,
        extra_bot_dirs=extra_bot_dirs,
        room_idle_timeout_s=room_idle_timeout_s,
        rate_limit_capacity=rate_limit_capacity,
        rate_limit_refill=rate_limit_refill,
        tunnel_manager=tunnel_manager,
        pre_analyze=pre_analyze,
    )


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Omok Web Analysis UI & Local/Remote Match Server."
    )
    parser.add_argument(
        "--host",
        default="127.0.0.1",
        help="Bind host (default: 127.0.0.1)",
    )
    parser.add_argument(
        "--port",
        type=int,
        default=8000,
        help="Bind port (default: 8000)",
    )
    parser.add_argument(
        "--remote-only",
        action="store_true",
        help="Disable local bot subprocess execution (recommended for public/tunnel hosting)",
    )
    parser.add_argument(
        "--allow-exe",
        action="append",
        default=[],
        metavar="PATH",
        help="Explicitly allow an additional local bot executable path (repeatable)",
    )
    parser.add_argument(
        "--publish-token",
        default=None,
        help="Shared secret for arena --publish (required for publishing under --remote-only)",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress per-request HTTP access logs",
    )
    parser.add_argument(
        "--open",
        action="store_true",
        dest="open_browser",
        help="Automatically open the web UI in the default browser once started",
    )
    parser.add_argument(
        "--pre-analyze",
        action="store_true",
        help="Enable opt-in live review cache warming in local human-vs-bot rooms",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    parser = build_arg_parser()
    ns = parser.parse_args(argv)

    try:
        server = create_server(
            host=ns.host,
            port=ns.port,
            quiet=ns.quiet,
            remote_only=ns.remote_only,
            allowed_executables=ns.allow_exe,
            publish_token=ns.publish_token,
            pre_analyze=ns.pre_analyze,
        )
    except OSError:
        if not ns.open_browser or ns.port == 0:
            raise
        # In one-click launcher mode, automatically pick a free port if default 8000 is busy.
        server = create_server(
            host=ns.host,
            port=0,
            quiet=ns.quiet,
            remote_only=ns.remote_only,
            allowed_executables=ns.allow_exe,
            publish_token=ns.publish_token,
            pre_analyze=ns.pre_analyze,
        )
    actual_host, actual_port = server.server_address[:2]
    display_host = "localhost" if actual_host in ("0.0.0.0", "") else actual_host
    mode_note = " [remote-only]" if ns.remote_only else ""
    url = f"http://{display_host}:{actual_port}/"
    print(f"Omok Analysis & Match Server{mode_note} running at {url}", flush=True)
    print(f"Live experiments page: {url}experiments", flush=True)
    print(f"Remote Bridge download: {url}bridge.py", flush=True)
    if ns.open_browser:
        import webbrowser

        print("브라우저에서 오목 화면을 엽니다. 사용을 마칠 때만 이 창을 닫으세요.", flush=True)
        webbrowser.open(url)
    try:
        server.serve_forever(poll_interval=0.25)
    except KeyboardInterrupt:
        print("\nShutting down server and cleaning up active bot processes...", flush=True)
    finally:
        server.shutdown_rooms()
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
