"""Tests for live experiment feed, publish guard, invite route, and bridge --ui form."""

from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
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
        self.assertIn("py -3", text)
        self.assertIn("curl.exe -fsS", text)
        self.assertIn('"%~x1"==".exe"', text)
        self.assertEqual(_req(base + "/launch/ab12;calc.bat")[0], 404)

    def test_remote_only_requires_token(self) -> None:
        _, base = self._serve(remote_only=True)
        ev = {"type": "start", "name_a": "A", "name_b": "B", "total_games": 1}
        self.assertEqual(_req(base + "/api/experiments/x1/events", ev)[0], 403)
        self.assertEqual(_req(base + "/api/pick-local-bot", {})[0], 403)
        _, base2 = self._serve(remote_only=True, publish_token="s3cret")
        self.assertEqual(_req(base2 + "/api/experiments/x1/events", ev)[0], 403)
        self.assertEqual(_req(base2 + "/api/experiments/x1/events", ev, {"X-Publish-Token": "wrong"})[0], 403)
        self.assertEqual(_req(base2 + "/api/experiments/x1/events", ev, {"X-Publish-Token": "s3cret"})[0], 200)

    def test_pick_local_bot_registers_and_lists(self) -> None:
        _, base = self._serve()
        with tempfile.NamedTemporaryFile(suffix=".exe", delete=False) as f:
            exe = f.name
        self.addCleanup(lambda: Path(exe).unlink(missing_ok=True))

        # Empty path must be rejected (400) under the direct-path API contract.
        st_empty, _ = _req(base + "/api/pick-local-bot", {})
        self.assertEqual(st_empty, 400)

        st, body = _req(base + "/api/pick-local-bot", {"path": exe})
        self.assertEqual(st, 200)
        data = json.loads(body)
        self.assertFalse(data["cancelled"])
        self.assertEqual(Path(data["path"]).resolve(), Path(exe).resolve())

        st, bots_body = _req(base + "/api/local-bots")
        self.assertEqual(st, 200)
        paths = [Path(e["path"]).resolve() for e in json.loads(bots_body)["executables"]]
        self.assertIn(Path(exe).resolve(), paths)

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
        # Windows Explorer "Copy as path" wraps paths in double quotes
        ok_q, err_q = bridge.validate_form({"server": "http://h:8000", "room": "AB12", "bot": f'"{exe}"', "name": "n", "args": ""})
        self.assertEqual(err_q, "")
        self.assertEqual(ok_q["bot"], exe)
        for bad in (
            {"server": "ftp://h", "room": "AB12", "bot": exe},
            {"server": "http://h", "room": "A", "bot": exe},
            {"server": "http://h", "room": "AB12", "bot": "nope.exe"},
            "str",
        ):
            self.assertIsNone(bridge.validate_form(bad)[0])


_FAST_MOCK_BOT = """\
import sys
row = int(sys.argv[1])
board = [[0]*15 for _ in range(15)]
role = sys.stdin.readline().strip()
def pick():
    for c in range(15):
        if board[row][c] == 0:
            board[row][c] = 1
            return row, c
    for r in range(15):
        for c in range(15):
            if board[r][c] == 0:
                board[r][c] = 1
                return r, c
    return 0, 0
if role == "0":
    r, c = pick()
    print(f"COMP, {r}, {c}", flush=True)
for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    parts = [p.strip() for p in line.replace(":", ",").split(",")]
    if len(parts) >= 3 and parts[0].upper() == "PLAYER":
        board[int(parts[1])][int(parts[2])] = 2
        r, c = pick()
        print(f"COMP, {r}, {c}", flush=True)
"""


class RemoteMultiRoundTests(unittest.TestCase):
    def _serve(self):
        srv = create_server(host="127.0.0.1", port=0, quiet=True, remote_only=True)
        threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True).start()
        self.addCleanup(lambda: (srv.shutdown(), srv.server_close()))
        return f"http://127.0.0.1:{srv.server_address[1]}"

    def _wait_status(self, base: str, code: str, want: str, timeout: float = 20.0) -> dict:
        deadline = time.monotonic() + timeout
        last = {}
        while time.monotonic() < deadline:
            _, body = _req(f"{base}/api/rooms/{code}")
            last = json.loads(body)
            if last.get("status") == want:
                return last
            time.sleep(0.05)
        self.fail(f"Room {code} did not reach {want!r} within {timeout}s (last={last.get('status')})")

    def test_multi_round_persistent_bridges_and_archive(self) -> None:
        base = self._serve()
        with tempfile.NamedTemporaryFile("w", suffix=".py", delete=False, encoding="utf-8") as f:
            f.write(_FAST_MOCK_BOT)
            mock_bot = f.name
        self.addCleanup(lambda: Path(mock_bot).unlink(missing_ok=True))

        st, body = _req(
            f"{base}/api/rooms",
            {"mode": "remote_bot_vs_bot", "games": 1, "opening_mode": "none", "time_limit_ms": 5000, "delay_ms": 0},
        )
        self.assertEqual(st, 201)
        created = json.loads(body)
        code = created["code"]
        owner = {"owner_token": created["owner_token"]}

        bridge_script = str(_TOOLS_DIR / "bridge.py")
        procs = []
        for slot, row, name in (("A", 4, "PersistA"), ("B", 11, "PersistB")):
            p = subprocess.Popen(
                [
                    sys.executable, bridge_script,
                    "--server", base, "--room", code,
                    "--bot", sys.executable, "--args", f'"{mock_bot}" {row}',
                    "--name", name, "--slot", slot, "--no-opening-flag", "--quiet",
                ],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            procs.append(p)
        try:
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                _, body = _req(f"{base}/api/rooms/{code}")
                snap = json.loads(body)
                if snap["slots"]["A"]["connected"] and snap["slots"]["B"]["connected"]:
                    break
                time.sleep(0.05)
            else:
                self.fail("Persistent bridges did not connect")

            # Round 1
            st, _ = _req(f"{base}/api/rooms/{code}/start", owner)
            self.assertEqual(st, 200)
            snap1 = self._wait_status(base, code, "finished")
            self.assertEqual(len(snap1["games"]), 1)
            self.assertEqual(snap1["rounds"], [])

            # Both bridges must still be alive and connected after Round 1
            for p in procs:
                self.assertIsNone(p.poll(), "Bridge exited prematurely after Round 1")
            self.assertTrue(snap1["slots"]["A"]["connected"])
            self.assertTrue(snap1["slots"]["B"]["connected"])

            # Invalid options on restart must fail 400 without mutating config
            st, _ = _req(f"{base}/api/rooms/{code}/start", {**owner, "games": 999})
            self.assertEqual(st, 400)
            _, body = _req(f"{base}/api/rooms/{code}")
            self.assertEqual(json.loads(body)["config"]["games"], 1)

            # Round 2 with updated options
            st, _ = _req(
                f"{base}/api/rooms/{code}/start",
                {**owner, "games": 2, "swap_colors": True, "opening_mode": "suite",
                 "time_limit_ms": 4000, "delay_ms": 0},
            )
            self.assertEqual(st, 200)
            snap2 = self._wait_status(base, code, "finished")
            self.assertEqual(len(snap2["games"]), 2)
            self.assertEqual(snap2["config"]["games"], 2)
            self.assertEqual(snap2["config"]["opening_mode"], "suite")
            self.assertEqual(snap2["config"]["time_limit_ms"], 4000)

            # Round 1 must be archived and retrievable
            self.assertEqual(len(snap2["rounds"]), 1)
            self.assertEqual(snap2["rounds"][0]["round"], 1)
            self.assertEqual(snap2["rounds"][0]["games"], 1)
            st, rbody = _req(f"{base}/api/rooms/{code}/rounds/1")
            self.assertEqual(st, 200)
            r1 = json.loads(rbody)
            self.assertEqual(r1["config"]["opening_mode"], "none")
            self.assertEqual(len(r1["games"]), 1)
            self.assertEqual(_req(f"{base}/api/rooms/{code}/rounds/99")[0], 404)
        finally:
            for p in procs:
                if p.poll() is None:
                    p.terminate()
                    try:
                        p.wait(timeout=3.0)
                    except subprocess.TimeoutExpired:
                        p.kill()
                        p.wait(timeout=2.0)
                if p.stdout:
                    p.stdout.close()
                if p.stderr:
                    p.stderr.close()

    def test_stop_keeps_slots_connected_and_leave_releases_slot(self) -> None:
        base = self._serve()
        st, body = _req(f"{base}/api/rooms", {"mode": "remote_bot_vs_bot", "games": 2, "time_limit_ms": 5000})
        self.assertEqual(st, 201)
        created = json.loads(body)
        code = created["code"]
        owner = {"owner_token": created["owner_token"]}

        st, ba = _req(f"{base}/api/rooms/{code}/join", {"name": "BotA", "slot": "A"})
        self.assertEqual(st, 200)
        st, bb = _req(f"{base}/api/rooms/{code}/join", {"name": "BotB", "slot": "B"})
        self.assertEqual(st, 200)
        tok_b = json.loads(bb)["token"]

        st, _ = _req(f"{base}/api/rooms/{code}/start", owner)
        self.assertEqual(st, 200)
        st, stopped = _req(f"{base}/api/rooms/{code}/stop", owner)
        self.assertEqual(st, 200)
        sdata = json.loads(stopped)
        self.assertEqual(sdata["status"], "stopped")
        self.assertTrue(sdata["slots"]["A"]["connected"])
        self.assertTrue(sdata["slots"]["B"]["connected"])

        # Can immediately start another round with updated options without re-joining
        st, _ = _req(f"{base}/api/rooms/{code}/start", {**owner, "games": 1, "time_limit_ms": 3000})
        self.assertEqual(st, 200)
        st, _ = _req(f"{base}/api/rooms/{code}/stop", owner)
        self.assertEqual(st, 200)

        # Leaving releases slot B so another bot can take it
        st, _ = _req(f"{base}/api/rooms/{code}/leave", {"token": tok_b})
        self.assertEqual(st, 200)
        _, snap_b = _req(f"{base}/api/rooms/{code}")
        self.assertFalse(json.loads(snap_b)["slots"]["B"]["connected"])
        st, _ = _req(f"{base}/api/rooms/{code}/join", {"name": "BotB2", "slot": "B"})
        self.assertEqual(st, 200)


if __name__ == "__main__":
    unittest.main()
