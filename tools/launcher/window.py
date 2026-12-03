"""Native app window (pywebview + WebView2) for the Omok launcher.

Everything that needs pywebview lives here so the launcher falls back to the default
browser when the module or the WebView2 runtime is missing.
"""
from __future__ import annotations

import base64
import binascii
import ctypes
import os
import re
from pathlib import Path

TITLE = "오목"
DESIGN_WIDTH, DESIGN_HEIGHT = 1366, 768
MIN_SIZE = (1280, 680)
MAX_SAVE_BYTES = 64 * 1024 * 1024
SAVE_TYPES = {  # extension -> dialog filter label
    ".json": "기보 (*.json)",
    ".png": "이미지 (*.png)",
    ".bat": "배치 파일 (*.bat)",
    ".py": "Python (*.py)",
    ".md": "Markdown (*.md)",
}
WEBVIEW2_CLIENT = "{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"
_UNSAFE_NAME = re.compile(r'[<>:"/\\|?*\x00-\x1f]')


def webview2_installed() -> bool:
    """True when the evergreen WebView2 runtime is registered (per machine or per user)."""
    if os.name != "nt":
        return False
    import winreg

    subkey = rf"SOFTWARE\Microsoft\EdgeUpdate\Clients\{WEBVIEW2_CLIENT}"
    for hive, view in ((winreg.HKEY_LOCAL_MACHINE, winreg.KEY_WOW64_32KEY),
                       (winreg.HKEY_LOCAL_MACHINE, winreg.KEY_WOW64_64KEY),
                       (winreg.HKEY_CURRENT_USER, 0)):
        try:
            with winreg.OpenKey(hive, subkey, 0, winreg.KEY_READ | view) as key:
                version = winreg.QueryValueEx(key, "pv")[0]
                if version and version != "0.0.0.0":
                    return True
        except OSError:
            continue
    return False


def available() -> bool:
    """A WebView2 runtime is registered and pywebview imports (an ImportError reaches the launcher log)."""
    if not webview2_installed():
        return False
    import webview  # noqa: F401
    return True


def fit_window(work_w: int, work_h: int) -> tuple[int, int, bool]:
    """Outer window size in logical pixels for a work area, and whether to start maximized."""
    if work_w < DESIGN_WIDTH or work_h < DESIGN_HEIGHT:
        return min(work_w, DESIGN_WIDTH), min(work_h, DESIGN_HEIGHT), True
    return DESIGN_WIDTH, DESIGN_HEIGHT, False


def work_area_logical() -> tuple[int, int]:
    """Primary-monitor work area (taskbar excluded) in DPI-independent pixels."""
    user32 = ctypes.windll.user32
    user32.SetProcessDPIAware()
    rect = (ctypes.c_long * 4)()
    user32.SystemParametersInfoW(0x0030, 0, rect, 0)  # SPI_GETWORKAREA
    dpi = user32.GetDpiForSystem() if hasattr(user32, "GetDpiForSystem") else 96
    scale = max(dpi, 96) / 96
    return int((rect[2] - rect[0]) / scale), int((rect[3] - rect[1]) / scale)


def safe_filename(name: object) -> str | None:
    """A bare file name with an allowed extension, or None."""
    if not isinstance(name, str):
        return None
    base = _UNSAFE_NAME.sub("_", os.path.basename(name.replace("\\", "/"))).strip(" .")
    if not base or Path(base).suffix.lower() not in SAVE_TYPES:
        return None
    return base[:120]


def focus_existing() -> bool:
    """Raise the window of an already running instance; False if there is none."""
    if os.name != "nt":
        return False
    user32 = ctypes.windll.user32
    hwnd = user32.FindWindowW(None, TITLE)
    if not hwnd:
        return False
    if user32.IsIconic(hwnd):
        user32.ShowWindow(hwnd, 9)  # SW_RESTORE
    user32.SetForegroundWindow(hwnd)
    return True


class WindowApi:
    """The one method the page calls through window.pywebview.api (validated)."""

    def __init__(self, save_dir: Path | None = None) -> None:
        self._save_dir = save_dir
        self._window = None

    def _attach(self, window) -> None:
        self._window = window

    def save_file(self, name: str, data_base64: str) -> dict:
        """Ask where to save, then write the file. Returns {ok, path} or {ok: False, cancelled|error}."""
        import webview

        filename = safe_filename(name)
        if filename is None:
            return {"ok": False, "error": "저장할 수 없는 파일 이름입니다."}
        try:
            data = base64.b64decode(data_base64, validate=True)
        except (binascii.Error, ValueError, TypeError):
            return {"ok": False, "error": "파일 내용이 올바르지 않습니다."}
        if len(data) > MAX_SAVE_BYTES:
            return {"ok": False, "error": "파일이 너무 큽니다."}
        ext = Path(filename).suffix.lower()
        chosen = self._window.create_file_dialog(
            webview.FileDialog.SAVE if hasattr(webview, "FileDialog") else webview.SAVE_DIALOG,
            directory=str(self._save_dir or Path.home() / "Documents"),
            save_filename=filename,
            file_types=(SAVE_TYPES[ext], "모든 파일 (*.*)"),
        )
        if not chosen:
            return {"ok": False, "cancelled": True}
        path = Path(chosen if isinstance(chosen, str) else chosen[0])
        if path.suffix.lower() != ext and not path.suffix:
            path = path.with_suffix(ext)
        try:
            path.write_bytes(data)
        except OSError as exc:
            return {"ok": False, "error": f"저장하지 못했습니다: {exc.strerror or exc}"}
        return {"ok": True, "path": str(path)}


def run(url: str, storage_dir: Path, icon: Path | None) -> None:
    """Open the app window and block until it is closed. Raises when WebView2 cannot start."""
    import webview

    width, height, maximized = fit_window(*work_area_logical())
    api = WindowApi()
    storage_dir.mkdir(parents=True, exist_ok=True)
    # localStorage (settings, first-run flag) must survive restarts: no private mode.
    webview.settings["ALLOW_DOWNLOADS"] = True
    window = webview.create_window(
        TITLE, url, js_api=api, width=width, height=height, min_size=MIN_SIZE,
        maximized=maximized, text_select=True, background_color="#0F141D",
    )
    api._attach(window)
    webview.start(gui="edgechromium", private_mode=False, storage_path=str(storage_dir),
                  icon=str(icon) if icon and icon.is_file() else None)
