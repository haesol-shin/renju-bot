"""Regression tests for desktop bundle upgrades, window shell selection and tunnel binary trust."""
from __future__ import annotations

import base64
import contextlib
import io
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest import mock

from tools.launcher import main as launcher, tunnel


class LauncherTests(unittest.TestCase):
    def test_upgrade_refreshes_same_size_staged_engine_and_migrates_settings(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            bundle = root / "bundle"
            bundle.mkdir()
            shipped = bundle / launcher.ENGINE_NAME
            shipped.write_bytes(b"new engine")
            staged = root / launcher.ENGINE_NAME
            staged.write_bytes(b"old engine")
            timestamp = staged.stat().st_mtime_ns
            os.utime(shipped, ns=(timestamp, timestamp))
            settings = root / "settings.json"
            settings.write_text(json.dumps({"engine": str(staged)}), encoding="utf-8")
            override = root / "custom.exe"
            override.write_bytes(b"custom exe")
            server = mock.Mock(server_address=("127.0.0.1", 12345))
            args = ["--console-log", "--no-browser"]

            with (mock.patch.object(launcher, "data_dir", return_value=root),
                  mock.patch.object(launcher, "bundle_dir", return_value=bundle),
                  mock.patch.object(launcher, "SingleInstance", return_value=mock.Mock(already=False)),
                  mock.patch.object(launcher.Watchdog, "run"),
                  mock.patch("tools.server.app.create_server", return_value=server),
                  mock.patch.object(tunnel, "CloudflareTunnelManager"),
                  contextlib.redirect_stdout(io.StringIO())):
                self.assertEqual(launcher.main(args), 0)
                self.assertEqual(staged.read_bytes(), b"new engine")
                self.assertNotIn("engine", launcher.load_settings(settings))

                self.assertEqual(launcher.main([*args, "--engine", str(override)]), 0)
                self.assertEqual(launcher.load_settings(settings)["engine"], str(override.resolve()))
                shipped.write_bytes(b"next build")
                self.assertEqual(launcher.main(args), 0)
                self.assertEqual(staged.read_bytes(), b"custom exe")

    def test_license_mode_prints_full_notice_without_starting_server(self):
        with mock.patch.object(launcher, "data_dir") as appdata, contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(launcher.main(["--license"]), 0)
        appdata.assert_not_called()
        self.assertEqual(out.getvalue(), (Path(__file__).resolve().parents[1] / "LICENSE").read_text(encoding="utf-8"))


class FakeServer:
    server_address = ("127.0.0.1", 4321)

    def __init__(self):
        self.stopped = threading.Event()
        self.heartbeat_hook = None
        self.shutdown_rooms = mock.Mock()
        self.server_close = mock.Mock()

    def serve_forever(self, poll_interval=0.5):
        self.stopped.wait(10)

    def shutdown(self):
        self.stopped.set()


class LauncherShellTests(unittest.TestCase):
    def test_choose_ui(self):
        cases = [
            (dict(no_browser=True, force_browser=False, window_available=True), "none"),
            (dict(no_browser=False, force_browser=True, window_available=True), "browser"),
            (dict(no_browser=False, force_browser=False, window_available=False), "browser"),
            (dict(no_browser=False, force_browser=False, window_available=True), "window"),
        ]
        for kwargs, expected in cases:
            with self.subTest(**kwargs):
                self.assertEqual(launcher.choose_ui(**kwargs), expected)

    def test_pick_port_keeps_the_origin_stable_unless_busy(self):
        self.assertEqual(launcher.pick_port(5555), 5555)
        with socket.socket() as holder:
            holder.bind(("127.0.0.1", 0))
            busy = holder.getsockname()[1]
            with mock.patch.object(launcher, "DEFAULT_PORT", busy):
                self.assertEqual(launcher.pick_port(0), 0)
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            free = probe.getsockname()[1]
        with mock.patch.object(launcher, "DEFAULT_PORT", free):
            self.assertEqual(launcher.pick_port(0), free)

    def run_main(self, args, shell):
        """Runs main() against a fake server; returns (exit code, server, webbrowser.open mock, temp root)."""
        server = FakeServer()
        with tempfile.TemporaryDirectory() as td, \
                mock.patch.object(launcher, "data_dir", return_value=Path(td)), \
                mock.patch.object(launcher, "SingleInstance", return_value=mock.Mock(already=False)), \
                mock.patch.object(launcher, "load_shell", return_value=shell) as load, \
                mock.patch.object(launcher, "FIRST_TAB_TIMEOUT", 0.05), \
                mock.patch.object(launcher.webbrowser, "open") as opened, \
                mock.patch("tools.server.app.create_server", return_value=server), \
                mock.patch.object(tunnel, "CloudflareTunnelManager"), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            code = launcher.main(["--console-log", *args])
            return code, server, opened, load, Path(td)

    def test_window_mode_ends_with_the_window_and_skips_the_browser(self):
        shell = mock.Mock()
        code, server, opened, _, _ = self.run_main([], shell)
        self.assertEqual(code, 0)
        shell.run.assert_called_once()
        url, storage, icon = shell.run.call_args.args
        self.assertEqual(url, "http://127.0.0.1:4321/")
        self.assertEqual(storage.name, "webview")
        self.assertEqual(icon.name, "omok.ico")
        opened.assert_not_called()
        self.assertTrue(server.stopped.is_set(), "server stops when the window closes")
        self.assertIsNone(server.heartbeat_hook, "no tab heartbeat in window mode")

    def test_window_failure_falls_back_to_the_browser(self):
        shell = mock.Mock()
        shell.run.side_effect = RuntimeError("WebView2 failed")
        code, server, opened, _, _ = self.run_main([], shell)
        self.assertEqual(code, 0)
        opened.assert_called_once_with("http://127.0.0.1:4321/")
        self.assertTrue(server.stopped.is_set())

    def test_missing_webview_runtime_uses_the_browser(self):
        code, _, opened, _, _ = self.run_main([], None)
        self.assertEqual(code, 0)
        opened.assert_called_once_with("http://127.0.0.1:4321/")

    def test_browser_flag_never_loads_the_window_module(self):
        shell = mock.Mock()
        _, _, opened, load, _ = self.run_main(["--browser"], shell)
        load.assert_not_called()
        shell.run.assert_not_called()
        opened.assert_called_once_with("http://127.0.0.1:4321/")

    def test_no_browser_opens_nothing(self):
        shell = mock.Mock()
        _, _, opened, load, _ = self.run_main(["--no-browser"], shell)
        load.assert_not_called()
        shell.run.assert_not_called()
        opened.assert_not_called()

    def test_browser_and_no_browser_conflict(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            launcher.main(["--browser", "--no-browser"])


class WindowApiTests(unittest.TestCase):
    def setUp(self):
        from tools.launcher import window
        self.window = window
        self.td = tempfile.TemporaryDirectory()
        self.addCleanup(self.td.cleanup)
        self.dialog = mock.Mock()
        self.api = window.WindowApi(Path(self.td.name))
        self.api._attach(mock.Mock(create_file_dialog=self.dialog))
        patcher = mock.patch.dict(sys.modules, {"webview": mock.Mock(SAVE_DIALOG=30)})
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_fit_window(self):
        self.assertEqual(self.window.fit_window(1920, 1040), (1366, 768, False))
        self.assertEqual(self.window.fit_window(1366, 728), (1366, 728, True))
        self.assertEqual(self.window.fit_window(1093, 550), (1093, 550, True))

    def test_safe_filename_keeps_only_known_types_and_bare_names(self):
        safe = self.window.safe_filename
        self.assertEqual(safe("omok-games-AB12.json"), "omok-games-AB12.json")
        self.assertEqual(safe("..\\..\\evil\\run.bat"), "run.bat")
        self.assertEqual(safe("a?b*.png"), "a_b_.png")
        for bad in ("tool.exe", "noext", "", ".json", None, 5):
            self.assertIsNone(safe(bad), bad)

    def test_save_file_writes_the_chosen_path(self):
        target = Path(self.td.name) / "picked.json"
        self.dialog.return_value = str(target)
        result = self.api.save_file("game.json", base64.b64encode("{\"기보\": 1}".encode()).decode())
        self.assertEqual(result, {"ok": True, "path": str(target)})
        self.assertEqual(target.read_text(encoding="utf-8"), "{\"기보\": 1}")
        self.assertEqual(self.dialog.call_args.kwargs["save_filename"], "game.json")

    def test_save_file_cancel_and_rejections_write_nothing(self):
        self.dialog.return_value = None
        self.assertEqual(self.api.save_file("game.json", "e30="), {"ok": False, "cancelled": True})
        self.assertFalse(self.api.save_file("virus.exe", "e30=")["ok"])
        self.assertFalse(self.api.save_file("game.json", "***not base64***")["ok"])
        self.assertEqual(self.dialog.call_count, 1)
        self.assertEqual(list(Path(self.td.name).iterdir()), [])


class TunnelTrustTests(unittest.TestCase):
    @unittest.skipUnless(os.name == "nt", "Authenticode uses Windows PowerShell")
    def test_authenticode_requires_valid_cloudflare_publisher(self):
        for code, signer, accepted in (
            (0, b"Cloudflare, Inc.\r\n", True),
            (0, b"Unrelated company\r\n", False),
            (0, b"Cloudflare, Inc. Test\r\n", False),
            (1, b"Cloudflare, Inc.\r\n", False),
        ):
            with (self.subTest(code=code, signer=signer),
                  mock.patch.object(tunnel, "verify_pe_executable", return_value=(True, "")),
                  mock.patch.object(tunnel.subprocess, "run", return_value=mock.Mock(returncode=code, stdout=signer))):
                self.assertEqual(tunnel.verify_cloudflared(Path("cloudflared.exe"))[0], accepted)
        with (mock.patch.object(tunnel, "verify_pe_executable", return_value=(True, "")),
              mock.patch.object(tunnel.subprocess, "run", side_effect=subprocess.TimeoutExpired("PowerShell", 15))):
            self.assertFalse(tunnel.verify_cloudflared(Path("cloudflared.exe"))[0])

    @unittest.skipUnless(os.name == "nt", "Authenticode uses Windows PowerShell")
    def test_authenticode_check_does_not_inherit_powershell7_module_path(self):
        run = mock.Mock(return_value=mock.Mock(returncode=0, stdout=b"Cloudflare, Inc.\r\n"))
        with (mock.patch.dict(os.environ, {"PSModulePath": r"C:\Program Files\PowerShell\7\Modules"}),
              mock.patch.object(tunnel, "verify_pe_executable", return_value=(True, "")),
              mock.patch.object(tunnel.subprocess, "run", run)):
            self.assertTrue(tunnel.verify_cloudflared(Path("cloudflared.exe"))[0])
        env = run.call_args.kwargs["env"]
        self.assertFalse(any(k.upper() == "PSMODULEPATH" for k in env))

    def test_checks_download_and_cache_before_execution(self):
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "cloudflared.exe"
            manager = tunnel.CloudflareTunnelManager(binary_path=path)
            pending = path.with_suffix(".download.exe")
            stopped = threading.Event()

            def download(*args, **kwargs):
                response = io.BytesIO(b"downloaded binary")
                response.headers = {"Content-Length": "17"}
                return response

            with (mock.patch.object(tunnel.urllib.request, "urlopen", side_effect=download) as fetch,
                  mock.patch.object(tunnel, "verify_cloudflared", return_value=(True, "")) as verify):
                self.assertTrue(manager._ensure_binary(stopped))
                self.assertEqual(path.read_bytes(), b"downloaded binary")
                self.assertTrue(manager._ensure_binary(stopped))
                fetch.assert_called_once()
                self.assertEqual(verify.call_args_list, [mock.call(pending), mock.call(path)])

                verify.reset_mock(return_value=True)
                verify.return_value = (False, "invalid signature")
                path.write_bytes(b"tampered cache")
                self.assertFalse(manager._ensure_binary(stopped))
                self.assertEqual(verify.call_args_list, [mock.call(path), mock.call(pending)])
                self.assertEqual(manager.status()["error_code"], "verify_failed")
                self.assertFalse(path.exists())
                self.assertFalse(pending.exists())


class IconTests(unittest.TestCase):
    def test_ico_carries_every_windows_scaling_size(self):
        import struct

        data = (Path(__file__).resolve().parent / "launcher" / "omok.ico").read_bytes()
        count = struct.unpack("<H", data[4:6])[0]
        sizes = [data[6 + 16 * i] or 256 for i in range(count)]
        self.assertEqual(sizes, [16, 20, 24, 32, 40, 48, 64, 256])

    def test_small_sizes_use_one_pixel_lines_and_no_rim(self):
        from tools.launcher import make_icon

        small, large = make_icon.design(16), make_icon.design(256)
        self.assertEqual(small["rim"], 0.0)
        self.assertAlmostEqual(small["line"], 64 / 16)
        self.assertGreater(small["radius"], large["radius"])
        self.assertLess(large["rim"], 3.0)
