"""Omok desktop launcher: double-click -> local server on a free port + native app window.

Run from source: `python tools/launcher/main.py`; shipped as Omok.exe via tools/launcher/build.ps1.
Settings/logs live in %APPDATA%/Omok. The UI opens in a WebView2 window (pywebview) and the
process exits when that window closes; without WebView2 (or with --browser) it opens the default
browser instead and exits when the last tab closes.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
import shutil
import socket
import sys
import threading
import time
import urllib.request
import webbrowser
from pathlib import Path

ENGINE_NAME = "omok_bot.exe"
DEFAULT_PORT = 47213  # stable origin: localStorage (settings, first-run flag) is per origin incl. port
FIRST_TAB_TIMEOUT = 180.0  # browser mode: exit if no tab ever connects
CLOSE_GRACE = 8.0  # browser mode: survive page reloads / navigation
LOG_LIMIT = 1_000_000


def frozen() -> bool:
    return "__compiled__" in globals() or getattr(sys, "frozen", False)


def exe_dir() -> Path:
    if frozen():
        return Path(os.path.abspath(sys.argv[0])).parent
    return Path(__file__).resolve().parent


def bundle_dir() -> Path:
    return Path(__file__).resolve().parent


def data_dir() -> Path:
    base = os.environ.get("APPDATA") or str(Path.home() / "AppData" / "Roaming")
    d = Path(base) / "Omok"
    d.mkdir(parents=True, exist_ok=True)
    return d


def setup_logging(log_path: Path) -> None:
    """Windowed builds have no stdout/stderr; send both to the log file."""
    try:
        if log_path.exists() and log_path.stat().st_size > LOG_LIMIT:
            log_path.replace(log_path.with_suffix(".old.log"))
        stream = open(log_path, "a", encoding="utf-8", buffering=1)
    except OSError:
        return
    sys.stdout = stream
    sys.stderr = stream
    print(f"\n=== {time.strftime('%Y-%m-%d %H:%M:%S')} Omok launcher start ===")


def load_settings(path: Path) -> dict:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def save_settings(path: Path, data: dict) -> None:
    try:
        path.write_text(json.dumps(data, indent=2, ensure_ascii=False), encoding="utf-8")
    except OSError:
        pass


def locate_engine(explicit: str | None, settings: dict, appdata: Path, repo_root_hint: Path | None) -> Path | None:
    """Select an explicit override, the bundle, or a development engine."""
    staged = (appdata / ENGINE_NAME).resolve()
    saved = settings.get("engine")
    if isinstance(saved, str) and Path(saved).resolve() == staged:
        settings.pop("engine")
        saved = None
    if explicit is not None:
        path = Path(explicit).resolve()
        if not path.is_file() or path == staged:
            raise ValueError("--engine must name an existing executable outside the staging path")
        settings["engine"] = str(path)
        return path
    if isinstance(saved, str) and Path(saved).is_file():
        return Path(saved)
    for directory in (bundle_dir(), exe_dir()):
        path = directory / ENGINE_NAME
        if path.is_file():
            return path
    if repo_root_hint is not None:
        for rel in ("build/release", "build/Release", "build"):
            c = repo_root_hint / rel / ENGINE_NAME
            if c.is_file():
                return c
    return None


def engine_digest(path: Path) -> bytes:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(256 * 1024), b""):
            h.update(chunk)
    return h.digest()


def stage_engine(engine: Path, appdata: Path) -> Path:
    """Refresh the staged engine by content, independent of file timestamps."""
    dst = appdata / ENGINE_NAME
    if dst.is_file() and dst.stat().st_size == engine.stat().st_size:
        if engine_digest(dst) == engine_digest(engine):
            return dst
    temp = dst.with_suffix(".exe.tmp")
    try:
        shutil.copyfile(engine, temp)
        temp.replace(dst)
    finally:
        temp.unlink(missing_ok=True)
    return dst


def choose_ui(*, no_browser: bool, force_browser: bool, window_available: bool) -> str:
    """'none' (server only), 'browser', or 'window' (native pywebview window)."""
    if no_browser:
        return "none"
    if force_browser or not window_available:
        return "browser"
    return "window"


def pick_port(requested: int) -> int:
    """An explicit port as given; otherwise the stable default if free, else any free port (0)."""
    if requested:
        return requested
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        try:
            probe.bind(("127.0.0.1", DEFAULT_PORT))
        except OSError:
            return 0
    return DEFAULT_PORT


def _repo_on_path() -> None:
    """Source checkout: make `tools` importable. Frozen: modules are compiled in."""
    repo = Path(__file__).resolve().parents[2]
    if not frozen() and str(repo) not in sys.path:
        sys.path.insert(0, str(repo))


def load_shell():
    """The pywebview window module when WebView2 is usable, else None (browser fallback)."""
    try:
        _repo_on_path()
        from tools.launcher import window
        return window if window.available() else None
    except Exception as exc:
        print(f"app window unavailable ({exc!r}); using the browser", file=sys.stderr)
        return None


def focus_running_window() -> bool:
    try:
        _repo_on_path()
        from tools.launcher import window
        return window.focus_existing()
    except Exception:
        return False


class SingleInstance:
    """Named mutex so a second double-click just reopens the browser."""

    def __init__(self, name: str = "Local\\OmokLauncherSingleton") -> None:
        self.handle = None
        self.already = False
        if os.name == "nt":
            k32 = ctypes.windll.kernel32
            k32.CreateMutexW.restype = ctypes.c_void_p
            self.handle = k32.CreateMutexW(None, False, name)
            self.already = k32.GetLastError() == 183  # ERROR_ALREADY_EXISTS


def existing_url(port_file: Path) -> str | None:
    try:
        url = port_file.read_text(encoding="utf-8").strip()
        with urllib.request.urlopen(url, timeout=2) as r:
            if r.status == 200:
                return url
    except (OSError, ValueError):
        pass
    return None


class Watchdog:
    def __init__(self, server, keep_alive: bool) -> None:
        self.server = server
        self.keep_alive = keep_alive
        self.lock = threading.Lock()
        self.tabs = 0
        self.seen = False
        self.zero_since: float | None = time.monotonic()

    def hook(self, delta: int) -> None:
        with self.lock:
            self.tabs += delta
            self.seen = True
            self.zero_since = time.monotonic() if self.tabs <= 0 else None

    def run(self) -> None:
        start = time.monotonic()
        while True:
            time.sleep(1.0)
            if self.keep_alive:
                continue
            with self.lock:
                idle = self.zero_since is not None
                waited = time.monotonic() - (self.zero_since or 0)
                seen = self.seen
            if idle and ((seen and waited > CLOSE_GRACE) or (not seen and time.monotonic() - start > FIRST_TAB_TIMEOUT)):
                print("No browser tab connected; shutting down.")
                threading.Thread(target=self.server.shutdown, daemon=True).start()
                return


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    if args[:1] == ["-c"]:
        # The server's tkinter file picker re-invokes sys.executable; unsupported in the packaged exe.
        return 2
    ap = argparse.ArgumentParser(description="Omok desktop launcher")
    ap.add_argument("--engine", help="save a path to a custom engine (default: bundled, then beside exe)")
    ap.add_argument("--license", action="store_true", help="print the MIT license and exit")
    ap.add_argument("--port", type=int, default=0, help="port (default: a stable port, or any free one if busy)")
    shell_mode = ap.add_mutually_exclusive_group()
    shell_mode.add_argument("--no-browser", action="store_true", help="serve only: open neither a window nor the browser")
    shell_mode.add_argument("--browser", action="store_true", help="open the default browser instead of the app window")
    ap.add_argument("--keep-alive", action="store_true", help="do not exit when the window or browser tabs close")
    ap.add_argument("--console-log", action="store_true", help="log to console instead of %%APPDATA%%/Omok/launcher.log")
    ns = ap.parse_args(args)
    if ns.license:
        if sys.stdout is not None:
            root = bundle_dir() if frozen() else bundle_dir().parents[1]
            print((root / "LICENSE").read_text(encoding="utf-8"), end="")
        return 0

    appdata = data_dir()
    if not ns.console_log:
        setup_logging(appdata / "launcher.log")
    settings_path = appdata / "settings.json"
    settings = load_settings(settings_path)
    port_file = appdata / "server.url"

    inst = SingleInstance()
    if inst.already:
        url = existing_url(port_file)
        if url:
            if not ns.no_browser:
                if ns.browser or not focus_running_window():
                    webbrowser.open(url)
            return 0

    # Source checkout: make `tools` importable. Frozen: modules are compiled in.
    repo = Path(__file__).resolve().parents[2]
    if not frozen() and str(repo) not in sys.path:
        sys.path.insert(0, str(repo))
    from tools.launcher.tunnel import CloudflareTunnelManager
    from tools.server.app import create_server

    try:
        engine = locate_engine(ns.engine, settings, appdata, None if frozen() else repo)
        if engine is None:
            print(f"{ENGINE_NAME} not found bundled or beside the exe; local bot unavailable.")
            (appdata / ENGINE_NAME).unlink(missing_ok=True)
        else:
            engine = stage_engine(engine, appdata)
            print(f"engine: {engine}")
    except (OSError, ValueError) as exc:
        print(f"engine setup failed: {exc}", file=sys.stderr)
        return 2

    tunnel_mgr = CloudflareTunnelManager(binary_path=appdata / "bin" / "cloudflared.exe")
    server = create_server(
        host="127.0.0.1",
        port=pick_port(ns.port),
        repo_root=appdata,
        quiet=True,
        tunnel_manager=tunnel_mgr,
    )
    wd = Watchdog(server, ns.keep_alive)
    port = server.server_address[1]
    url = f"http://127.0.0.1:{port}/"
    try:
        port_file.write_text(url, encoding="utf-8")
    except OSError:
        pass
    settings["last_url"] = url
    save_settings(settings_path, settings)
    print(f"serving {url}")

    shell = load_shell() if not (ns.no_browser or ns.browser) else None
    ui = choose_ui(no_browser=ns.no_browser, force_browser=ns.browser, window_available=shell is not None)
    print(f"ui: {ui}")
    serve = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.25}, daemon=True)

    def watch_browser_tabs() -> None:
        server.heartbeat_hook = wd.hook
        threading.Thread(target=wd.run, daemon=True).start()

    try:
        if ui == "window":
            serve.start()
            try:
                shell.run(url, appdata / "webview", bundle_dir() / "omok.ico")
            except Exception as exc:  # WebView2 could not start: use the browser as before
                print(f"app window failed ({exc!r}); opening the browser instead", file=sys.stderr)
                ui = "browser"
                watch_browser_tabs()
                webbrowser.open(url)
            if ui == "browser" or ns.keep_alive:
                serve.join()
        else:
            watch_browser_tabs()
            serve.start()
            if ui == "browser":
                webbrowser.open(url)
            serve.join()
    except KeyboardInterrupt:
        pass
    finally:
        if serve.is_alive():
            server.shutdown()
        server.shutdown_rooms()
        server.server_close()
        try:
            port_file.unlink()
        except OSError:
            pass
        print("stopped.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
