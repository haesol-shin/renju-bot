"""Regression tests for desktop bundle upgrades and tunnel binary trust."""
from __future__ import annotations

import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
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
