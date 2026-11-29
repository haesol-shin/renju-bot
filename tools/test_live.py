"""Tests for live experiment feed, publish guard, invite route, and bridge --ui form."""

from __future__ import annotations

import json
from pathlib import Path
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request

_TOOLS_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(_TOOLS_DIR.parent))
sys.path.insert(0, str(_TOOLS_DIR))

import bridge  # noqa: E402
from tools.arena import ExperimentPublisher  # noqa: E402
from tools.server.app import create_server  # noqa: E402
from tools.server.experiments import EventError, ExperimentRegistry  # noqa: E402


def _req(url: str, payload=None, headers=None):
    data = json.dumps(payload).encode() if payload is not None else None
    h = {"Content-Type": "application/json", **(headers or {})}
    req = urllib.request.Request(url, data=data, headers=h, method="POST" if data is not None else "GET")
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()


class RegistryTests(unittest.TestCase):
    def setUp(self) -> None:
        self.reg = ExperimentRegistry()
        self.reg.publish("e1", {"type": "start", "name_a": "A", "name_b": "B", "total_games": 2})
        self.reg.publish("e1", {"type": "game_start", "game_index": 1, "black_name": "A", "white_name": "B"})

    def test_move_and_tally(self) -> None:
        self.reg.publish("e1", {"type": "move", "game_index": 1, "turn": 1, "row": 7, "col": 7, "color": "BLACK", "time_ms": 12.5})
        self.reg.publish("e1", {"type": "game_end", "game_index": 1, "winner_name": "A", "reason": "FIVE"})
        exp = self.reg.get("e1")
        self.assertEqual(exp["wins"], {"A": 1})
        self.assertEqual(exp["games_done"], 1)
        self.assertEqual(exp["max_time_ms"], 12.5)

    def test_rejects_bad_input(self) -> None:
        bad = [
            {"type": "move", "game_index": 1, "turn": 1, "row": 99, "col": 0, "color": "BLACK"},
            {"type": "move", "game_index": 1, "turn": 1, "row": 1, "col": 1, "color": "RED"},
            {"type": "move", "game_index": 1, "turn": 1, "row": 1, "col": 1, "color": "BLACK", "time_ms": float("nan")},
            {"type": "move", "game_index": True, "turn": 1, "row": 1, "col": 1, "color": "BLACK"},
            {"type": "nope"},
        ]
        for ev in bad:
            with self.assertRaises(EventError, msg=str(ev)):
                self.reg.publish("e1", ev)
        with self.assertRaises(EventError):
            self.reg.publish("../x", {"type": "end"})

    def test_text_is_clipped(self) -> None:
        self.reg.publish("e1", {"type": "game_start", "game_index": 2, "black_name": "<img onerror=x>" * 20, "white_name": "B"})
        self.assertLessEqual(len(self.reg.get("e1")["games"][1]["black_name"]), 64)


class ServerPublishTests(unittest.TestCase):
    def _serve(self, **kw):
        srv = create_server(host="127.0.0.1", port=0, quiet=True, **kw)
        threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True).start()
        self.addCleanup(lambda: (srv.shutdown(), srv.server_close()))
        return srv, f"http://127.0.0.1:{srv.server_address[1]}"

    def test_publish_flow_and_pages(self) -> None:
        _, base = self._serve()
        st, _ = _req(base + "/api/experiments/x1/events", {"type": "start", "name_a": "A", "name_b": "B", "total_games": 1})
        self.assertEqual(st, 200)
        st, body = _req(base + "/api/experiments/x1/events", {"type": "move", "game_index": 1})
        self.assertEqual(st, 400)
        st, body = _req(base + "/api/experiments/x1")
        self.assertEqual(json.loads(body)["name_a"], "A")
        self.assertEqual(_req(base + "/api/experiments/zzz")[0], 404)
        self.assertEqual(_req(base + "/experiments")[0], 200)
        st, body = _req(base + "/join/AB12")
        self.assertEqual(st, 200)
        self.assertIn(b"joinCodeInput", body)

    def test_launcher_bat(self) -> None:
        _, base = self._serve()
        st, body = _req(base + "/launch/ab12.bat")
        self.assertEqual(st, 200)
        text = body.decode("utf-8")
        self.assertIn(f"--server {base} --room AB12", text)
        self.assertIn('--bot "%~1"', text)
        self.assertEqual(_req(base + "/launch/ab12;calc.bat")[0], 404)

    def test_remote_only_requires_token(self) -> None:
        _, base = self._serve(remote_only=True)
        ev = {"type": "start", "name_a": "A", "name_b": "B", "total_games": 1}
        self.assertEqual(_req(base + "/api/experiments/x1/events", ev)[0], 403)
        _, base2 = self._serve(remote_only=True, publish_token="s3cret")
        self.assertEqual(_req(base2 + "/api/experiments/x1/events", ev)[0], 403)
        self.assertEqual(_req(base2 + "/api/experiments/x1/events", ev, {"X-Publish-Token": "wrong"})[0], 403)
        self.assertEqual(_req(base2 + "/api/experiments/x1/events", ev, {"X-Publish-Token": "s3cret"})[0], 200)

    def test_arena_publisher_streams_events(self) -> None:
        _, base = self._serve()
        pub = ExperimentPublisher(base, "arena1")
        pub.publish({"type": "start", "name_a": "A", "name_b": "B", "total_games": 1})
        pub.publish({"type": "game_start", "game_index": 1, "black_name": "A", "white_name": "B", "opening_moves": []})
        pub.publish({"type": "move", "game_index": 1, "turn": 1, "row": 7, "col": 7, "color": "BLACK", "time_ms": 3.0})
        pub.publish({"type": "end"})
        pub.close()
        st, body = _req(base + "/api/experiments/arena1")
        data = json.loads(body)
        self.assertEqual(data["status"], "finished")
        self.assertEqual(len(data["games"][0]["moves"]), 1)

    def test_publisher_survives_dead_server(self) -> None:
        pub = ExperimentPublisher("http://127.0.0.1:9", "dead")
        pub.publish({"type": "end"})
        pub.close()  # must not raise or hang


class BridgeFormTests(unittest.TestCase):
    def test_validate_form(self) -> None:
        with tempfile.NamedTemporaryFile(suffix=".exe", delete=False) as f:
            exe = f.name
        self.addCleanup(lambda: Path(exe).unlink(missing_ok=True))
        ok, err = bridge.validate_form({"server": "http://h:8000", "room": "AB12", "bot": exe, "name": "n", "args": ""})
        self.assertEqual(err, "")
        self.assertEqual(ok["room"], "AB12")
        for bad in (
            {"server": "ftp://h", "room": "AB12", "bot": exe},
            {"server": "http://h", "room": "A", "bot": exe},
            {"server": "http://h", "room": "AB12", "bot": "nope.exe"},
            "str",
        ):
            self.assertIsNone(bridge.validate_form(bad)[0])


if __name__ == "__main__":
    unittest.main()
