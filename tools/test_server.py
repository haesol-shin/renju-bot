"""Integration tests for the web analysis UI, match server, and remote bridge.

Uses an ephemeral localhost port (127.0.0.1:0) and inline temporary Python mock bots.
Run with:
    python -m unittest discover -s tools -p "test_server.py" -v
"""

from __future__ import annotations

import gzip
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest import mock
import urllib.error
import urllib.parse
import urllib.request

_TOOLS_DIR = Path(__file__).resolve().parent
_REPO_ROOT = _TOOLS_DIR.parent
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tools.server.app import create_server


MOCK_BOT_SOURCE = r'''
import argparse
import json
import re
import sys

def parse_opening(spec):
    moves = []
    if not spec:
        return moves
    for part in spec.split(";"):
        part = part.strip()
        if not part:
            continue
        r, c = part.split(",")
        moves.append((int(r), int(c)))
    return moves

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--opening", default="")
    p.add_argument("--debug", action="store_true")
    p.add_argument("--strategy", default="")
    p.add_argument("--row", type=int, default=-1)
    p.add_argument("--format", default="comp")
    p.add_argument("--blunder", action="store_true")
    args, _ = p.parse_known_args()

    board = [[0] * 15 for _ in range(15)]
    move_count = 0
    for r, c in parse_opening(args.opening):
        board[r][c] = 1 if (move_count % 2 == 0) else 2
        move_count += 1

    role_line = sys.stdin.readline()
    if not role_line:
        return
    role = int(role_line.strip())  # 0 = Black, 1 = White
    my_stone = 1 if role == 0 else 2
    opp_stone = 2 if my_stone == 1 else 1
    pref_row = args.row if args.row >= 0 else (7 if role == 0 else 8)
    my_turn_idx = 0

    def choose_move():
        # Prefer contiguous cells on pref_row starting from col 3 for quick deterministic 5-in-a-row
        for c in range(3, 15):
            if board[pref_row][c] == 0:
                return (pref_row, c)
        for r in range(15):
            for c in range(15):
                if board[r][c] == 0:
                    return (r, c)
        return (0, 0)

    def play_my_move():
        nonlocal move_count, my_turn_idx
        r, c = choose_move()
        board[r][c] = my_stone
        move_count += 1
        my_turn_idx += 1
        if args.debug:
            score = 500 if (not args.blunder or my_turn_idx == 1) else -250
            metric = {
                "type": "search_metrics",
                "turn": move_count,
                "color": "BLACK" if my_stone == 1 else "WHITE",
                "move": [r, c],
                "time_ms": 5,
                "depth": 4,
                "nodes": 1200,
                "nps": 240000,
                "candidates": 10,
                "score": score,
                "vcf": False,
                "tt_hit_rate": 0.25,
                "pv": [[r, c], [r, min(14, c + 1)]],
                "top_moves": [[r, c, score], [min(14, r + 1), c, score - 50]],
            }
            sys.stderr.write(json.dumps(metric) + "\n")
            sys.stderr.flush()
        if args.format == "com":
            sys.stdout.write(f"COM: {r}, {c}\n")
        else:
            sys.stdout.write(f"COMP, {r}, {c}\n")
        sys.stdout.flush()

    # Spec §4.2: turn starts at move_count % 2 (0=Black, 1=White)
    if (move_count % 2) == role:
        play_my_move()

    coord_re = re.compile(r"^\s*PLAYER\s*[,:]\s*(\d+)\s*,\s*(\d+)\s*$", re.IGNORECASE)
    for line in sys.stdin:
        m = coord_re.match(line)
        if not m:
            continue
        orow, ocol = int(m.group(1)), int(m.group(2))
        board[orow][ocol] = opp_stone
        move_count += 1
        play_my_move()

if __name__ == "__main__":
    main()
'''


class MatchServerIntegrationTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls._tmpdir = tempfile.TemporaryDirectory()
        cls.mock_bot_path = Path(cls._tmpdir.name) / "mock_bot.py"
        cls.mock_bot_path.write_text(MOCK_BOT_SOURCE, encoding="utf-8")

        cls.server = create_server(
            host="127.0.0.1",
            port=0,
            quiet=True,
            trusted_executables=[sys.executable],
        )
        cls.port = cls.server.server_address[1]
        cls.base_url = f"http://127.0.0.1:{cls.port}"
        cls._server_thread = threading.Thread(
            target=cls.server.serve_forever,
            kwargs={"poll_interval": 0.05},
            daemon=True,
        )
        cls._server_thread.start()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.server.shutdown_rooms()
        cls.server.shutdown()
        cls.server.server_close()
        cls._server_thread.join(timeout=2.0)
        cls._tmpdir.cleanup()

    def _http_raw(
        self,
        method: str,
        path: str,
        payload: dict | None = None,
        timeout: float = 15.0,
    ) -> tuple[int, str, bytes]:
        url = self.base_url + path
        data = None
        headers = {}
        if payload is not None:
            data = json.dumps(payload).encode("utf-8")
            headers["Content-Type"] = "application/json"
        elif method.upper() == "POST":
            headers["Content-Type"] = "application/json"
        req = urllib.request.Request(url, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                return resp.status, resp.headers.get("Content-Type", ""), resp.read()
        except urllib.error.HTTPError as exc:
            return exc.code, exc.headers.get("Content-Type", ""), exc.read()

    def _http_json(
        self,
        method: str,
        path: str,
        payload: dict | None = None,
        timeout: float = 15.0,
    ) -> tuple[int, dict]:
        status, _ct, raw = self._http_raw(method, path, payload, timeout=timeout)
        body = json.loads(raw.decode("utf-8")) if raw else {}
        return status, body

    def _wait_room_finished(self, code: str, timeout_s: float = 20.0) -> dict:
        deadline = time.monotonic() + timeout_s
        last = {}
        while time.monotonic() < deadline:
            st, snap = self._http_json("GET", f"/api/rooms/{code}")
            self.assertEqual(st, 200)
            last = snap
            if snap["status"] in ("finished", "stopped", "error"):
                return snap
            time.sleep(0.08)
        self.fail(f"Room {code} did not finish within {timeout_s}s; last status={last.get('status')}")

    # ------------------------------------------------------------------
    # 1. Static & Discovery Endpoints
    # ------------------------------------------------------------------
    def test_static_and_discovery_endpoints(self) -> None:
        st, ct, body = self._http_raw("GET", "/")
        self.assertEqual(st, 200)
        self.assertIn("text/html", ct)
        html = body.decode("utf-8")
        self.assertIn("15x15 렌주 규칙", html)
        self.assertIn("boardCanvas", html)
        self.assertIn("evalCanvas", html)
        self.assertIn('href="/license"', html)

        st, ct, body = self._http_raw("GET", "/license")
        self.assertEqual(st, 200)
        self.assertIn("text/plain", ct)
        self.assertEqual(body, (_REPO_ROOT / "LICENSE").read_bytes())

        st, ct, body = self._http_raw("GET", "/bridge.py")
        self.assertEqual(st, 200)
        script = body.decode("utf-8")
        self.assertIn("RemoteBridge", script)
        self.assertIn("urllib.request", script)

        st, info = self._http_json("GET", "/api/local-bots")
        self.assertEqual(st, 200)
        self.assertIn("executables", info)
        self.assertEqual(info["strategies"], ["best", "greedy", "alphabeta", "id_tt", "vcf"])

    def test_bundled_font_assets(self) -> None:
        assets = (
            ("Pretendard-Regular.woff2", "font/woff2", b"wOF2"),
            ("Pretendard-SemiBold.woff2", "font/woff2", b"wOF2"),
            ("LICENSE", "text/plain; charset=utf-8", b"SIL OPEN FONT LICENSE"),
        )
        for filename, content_type, signature in assets:
            with self.subTest(filename=filename):
                status, media_type, body = self._http_raw("GET", f"/fonts/{filename}")
                self.assertEqual((status, media_type), (200, content_type))
                self.assertIn(signature, body)
                self.assertEqual(body, (_REPO_ROOT / "tools/server/static/fonts" / filename).read_bytes())

    def test_static_gzip_compression_and_cache(self) -> None:
        from tools.server import app as app_mod

        def fetch(path: str, headers: dict[str, str] | None = None) -> tuple[int, dict[str, str], bytes]:
            req = urllib.request.Request(self.base_url + path, headers=headers or {}, method="GET")
            with urllib.request.urlopen(req, timeout=10.0) as resp:
                hdrs = {k.lower(): v for k, v in resp.headers.items()}
                return resp.status, hdrs, resp.read()

        # 1) Uncompressed vs gzip on /, /experiments, /bridge.py
        for path in ("/", "/experiments", "/bridge.py"):
            st_raw, hdr_raw, body_raw = fetch(path)
            self.assertEqual(st_raw, 200)
            self.assertNotIn("content-encoding", hdr_raw)
            self.assertEqual(hdr_raw.get("vary"), "Accept-Encoding")

            st_gz, hdr_gz, body_gz = fetch(path, {"Accept-Encoding": "gzip, deflate"})
            self.assertEqual(st_gz, 200)
            self.assertEqual(hdr_gz.get("content-encoding"), "gzip")
            self.assertEqual(hdr_gz.get("vary"), "Accept-Encoding")
            self.assertLess(len(body_gz), len(body_raw))
            self.assertEqual(gzip.decompress(body_gz), body_raw)

        # 2) Respect q=0 rejection
        st_q0, hdr_q0, body_q0 = fetch("/", {"Accept-Encoding": "gzip;q=0"})
        self.assertEqual(st_q0, 200)
        self.assertNotIn("content-encoding", hdr_q0)
        self.assertIn("15x15 렌주 규칙".encode(), body_q0)

        # 3) Cache returns the exact same compressed bytes object on repeat calls
        raw1, gz1 = app_mod._load_static_cached(app_mod.INDEX_HTML_PATH, inject_heartbeat=False)
        raw2, gz2 = app_mod._load_static_cached(app_mod.INDEX_HTML_PATH, inject_heartbeat=False)
        self.assertIs(raw1, raw2)
        self.assertIs(gz1, gz2)

    # ------------------------------------------------------------------
    # 2. Human vs Bot: move, reply, forbidden points, undo
    # ------------------------------------------------------------------
    def test_human_vs_bot_move_undo_and_forbidden(self) -> None:
        # Pre-populate a known Black 3-3 fork setup so forbidden_points is non-empty:
        # Black at (7,5),(7,6) and (5,7),(6,7) -> (7,7) is DOUBLE_THREE for Black!
        # Put White stones far away at (0,0), (0,1), (0,2), (0,3) to maintain alternating turns.
        initial_moves = [
            [7, 5], [0, 0],
            [7, 6], [0, 1],
            [5, 7], [0, 2],
            [6, 7], [0, 3],
        ]
        st, created = self._http_json(
            "POST",
            "/api/rooms",
            {
                "mode": "human_vs_bot",
                "human_color": "BLACK",
                "time_limit_ms": 5000,
                "initial_moves": initial_moves,
                "bot_b": {
                    "executable": sys.executable,
                    "args": f'"{self.mock_bot_path}" --row 10 --debug',
                    "name": "MockWhite",
                },
            },
        )
        self.assertEqual(st, 201)
        code = created["code"]
        room = created["room"]

        # Verify Black forbidden point (7, 7) is reported right away!
        self.assertIn([7, 7], room["current_game"]["forbidden_points"])
        self.assertEqual(room["current_game"]["forbidden_map"]["7,7"], "DOUBLE_THREE")

        st, room = self._http_json("POST", f"/api/rooms/{code}/start")
        self.assertEqual(st, 200)
        self.assertEqual(room["status"], "running")

        # Play legal human move (7, 4) -> bot should reply on row 10 with X-Ray metrics
        st, room = self._http_json("POST", f"/api/rooms/{code}/human-move", {"row": 7, "col": 4})
        self.assertEqual(st, 200)
        moves = room["current_game"]["moves"]
        self.assertEqual(len(moves), 10)  # 8 initial + human + bot
        self.assertEqual((moves[-2]["row"], moves[-2]["col"]), (7, 4))
        self.assertEqual(moves[-1]["row"], 10)
        self.assertIsNotNone(moves[-1]["metrics"])
        self.assertEqual(moves[-1]["metrics"]["depth"], 4)

        # Undo should revert the last pair (bot + human) back to 8 moves
        st, room = self._http_json("POST", f"/api/rooms/{code}/undo")
        self.assertEqual(st, 200)
        self.assertEqual(len(room["current_game"]["moves"]), 8)
        self.assertEqual(room["current_game"]["next_stone"], "BLACK")

        # Playing a different move after undo works cleanly with respawned bot
        st, room = self._http_json("POST", f"/api/rooms/{code}/human-move", {"row": 6, "col": 6})
        self.assertEqual(st, 200)
        self.assertEqual(len(room["current_game"]["moves"]), 10)
        self.assertEqual((room["current_game"]["moves"][-2]["row"], room["current_game"]["moves"][-2]["col"]), (6, 6))

        st, stopped = self._http_json("POST", f"/api/rooms/{code}/stop")
        self.assertEqual(st, 200)
        self.assertEqual(stopped["status"], "stopped")

    # ------------------------------------------------------------------
    # 3. Local Bot vs Bot: 2 swapped games, summary, blunders, branch-human
    # ------------------------------------------------------------------
    def test_local_bot_vs_bot_and_branch_human(self) -> None:
        st, created = self._http_json(
            "POST",
            "/api/rooms",
            {
                "mode": "local_bot_vs_bot",
                "games": 2,
                "swap_colors": True,
                "opening_mode": "none",
                "time_limit_ms": 5000,
                "delay_ms": 0,
                "bot_a": {
                    "executable": sys.executable,
                    "args": f'"{self.mock_bot_path}" --row 5 --debug --blunder',
                    "name": "LocalA",
                },
                "bot_b": {
                    "executable": sys.executable,
                    "args": f'"{self.mock_bot_path}" --row 9 --debug --format com',
                    "name": "LocalB",
                },
            },
        )
        self.assertEqual(st, 201)
        code = created["code"]

        st, _ = self._http_json("POST", f"/api/rooms/{code}/start")
        self.assertEqual(st, 200)

        snap = self._wait_room_finished(code, timeout_s=20.0)
        self.assertEqual(snap["status"], "finished")
        self.assertEqual(len(snap["games"]), 2)

        g1, g2 = snap["games"]
        # Colors swapped across the 2 games
        self.assertEqual(g1["black_side"], "A")
        self.assertEqual(g1["white_side"], "B")
        self.assertEqual(g2["black_side"], "B")
        self.assertEqual(g2["white_side"], "A")
        # In both games, Black goes first on unobstructed rows and wins 5-in-a-row on move 9
        self.assertEqual(g1["winner"], "A")
        self.assertEqual(g1["reason"], "FIVE_IN_A_ROW")
        self.assertEqual(g2["winner"], "B")
        self.assertEqual(g2["reason"], "FIVE_IN_A_ROW")

        # Blunder detection triggered on LocalA's score drop (+500 -> -250)
        self.assertGreaterEqual(len(g1["blunder_turns"]), 1)
        self.assertEqual(g1["blunder_turns"][0]["side"], "A")

        # Summary stats check
        summary = snap["summary"]
        self.assertEqual(summary["total_games"], 2)
        self.assertEqual(summary["bot_a"]["wins"], 1)
        self.assertEqual(summary["bot_a"]["losses"], 1)
        self.assertEqual(summary["bot_a"]["black_win_rate"], 100.0)
        self.assertEqual(summary["bot_a"]["white_win_rate"], 0.0)
        self.assertEqual(summary["reason_counts"]["FIVE_IN_A_ROW"], 2)
        self.assertIn("LocalA", summary["markdown"])
        self.assertIn("LocalB", summary["markdown"])

        # Branch-human from Game #1 at ply=3 (B, W, B -> next is WHITE)
        st, branched = self._http_json(
            "POST",
            f"/api/rooms/{code}/branch-human",
            {"game_index": 1, "ply": 3},
        )
        self.assertEqual(st, 201)
        b_code = branched["code"]
        b_room = branched["room"]
        self.assertEqual(b_room["mode"], "human_vs_bot")
        self.assertEqual(b_room["config"]["human_color"], "WHITE")
        self.assertEqual(len(b_room["current_game"]["moves"]), 3)
        self.assertEqual(b_room["current_game"]["next_stone"], "WHITE")

        # Human plays move 4 (WHITE) -> bot replies as BLACK on move 5!
        st, b_room = self._http_json("POST", f"/api/rooms/{b_code}/human-move", {"row": 12, "col": 12})
        self.assertEqual(st, 200)
        self.assertEqual(len(b_room["current_game"]["moves"]), 5)
        self.assertEqual(b_room["current_game"]["moves"][3]["color"], "WHITE")
        self.assertEqual(b_room["current_game"]["moves"][4]["color"], "BLACK")

        self._http_json("POST", f"/api/rooms/{b_code}/stop")

    # ------------------------------------------------------------------
    # 4. Remote Bot vs Bot via TWO real tools/bridge.py subprocesses
    # ------------------------------------------------------------------
    def test_remote_bot_vs_bot_with_real_bridges(self) -> None:
        st, created = self._http_json(
            "POST",
            "/api/rooms",
            {
                "mode": "remote_bot_vs_bot",
                "games": 2,
                "swap_colors": True,
                "opening_mode": "none",
                "time_limit_ms": 5000,
                "delay_ms": 0,
            },
        )
        self.assertEqual(st, 201)
        code = created["code"]

        bridge_script = str(_TOOLS_DIR / "bridge.py")
        proc_a = subprocess.Popen(
            [
                sys.executable,
                bridge_script,
                "--server",
                self.base_url,
                "--room",
                code,
                "--bot",
                sys.executable,
                "--args",
                f'"{self.mock_bot_path}" --row 4 --debug',
                "--name",
                "RemoteAlpha",
                "--slot",
                "A",
                "--quiet",
                "--exit-after-match",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        proc_b = subprocess.Popen(
            [
                sys.executable,
                bridge_script,
                "--server",
                self.base_url,
                "--room",
                code,
                "--bot",
                sys.executable,
                "--args",
                f'"{self.mock_bot_path}" --row 11 --debug --format com',
                "--name",
                "RemoteBeta",
                "--slot",
                "B",
                "--quiet",
                "--exit-after-match",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )

        try:
            # Wait for both remote bridges to connect
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                _, snap = self._http_json("GET", f"/api/rooms/{code}")
                if snap["slots"]["A"]["connected"] and snap["slots"]["B"]["connected"]:
                    break
                time.sleep(0.05)
            else:
                self.fail("Remote bridges failed to connect within 10s")

            self.assertEqual(snap["slots"]["A"]["name"], "RemoteAlpha")
            self.assertEqual(snap["slots"]["B"]["name"], "RemoteBeta")

            st, _ = self._http_json("POST", f"/api/rooms/{code}/start")
            self.assertEqual(st, 200)

            snap = self._wait_room_finished(code, timeout_s=25.0)
            self.assertEqual(snap["status"], "finished")
            self.assertEqual(len(snap["games"]), 2)
            self.assertEqual(snap["games"][0]["black_side"], "A")
            self.assertEqual(snap["games"][1]["black_side"], "B")
            self.assertEqual(snap["games"][0]["reason"], "FIVE_IN_A_ROW")
            self.assertEqual(snap["games"][1]["reason"], "FIVE_IN_A_ROW")

            # Verify metrics & pure local bot_time_ms were transmitted through bridge.py
            first_move = snap["games"][0]["moves"][0]
            self.assertIsNotNone(first_move["metrics"])
            self.assertGreaterEqual(first_move["time_ms"], 0.0)

            # Both bridge.py processes must exit cleanly with return code 0!
            rc_a = proc_a.wait(timeout=10.0)
            rc_b = proc_b.wait(timeout=10.0)
            self.assertEqual(rc_a, 0, f"Bridge A stderr: {proc_a.stderr.read() if proc_a.stderr else ''}")
            self.assertEqual(rc_b, 0, f"Bridge B stderr: {proc_b.stderr.read() if proc_b.stderr else ''}")
        finally:
            for p in (proc_a, proc_b):
                if p.poll() is None:
                    p.terminate()
                    try:
                        p.wait(timeout=2.0)
                    except subprocess.TimeoutExpired:
                        p.kill()
                        p.wait(timeout=2.0)
                if p.stdout:
                    p.stdout.close()
                if p.stderr:
                    p.stderr.close()

    # ------------------------------------------------------------------
    # 5. Remote turn_id Idempotency
    # ------------------------------------------------------------------
    def test_remote_turn_id_idempotency(self) -> None:
        st, created = self._http_json(
            "POST",
            "/api/rooms",
            {"mode": "remote_bot_vs_bot", "games": 1, "time_limit_ms": 5000},
        )
        self.assertEqual(st, 201)
        code = created["code"]

        st, join_a = self._http_json("POST", f"/api/rooms/{code}/join", {"name": "IdemA", "slot": "A"})
        self.assertEqual(st, 200)
        st, join_b = self._http_json("POST", f"/api/rooms/{code}/join", {"name": "IdemB", "slot": "B"})
        self.assertEqual(st, 200)

        st, _ = self._http_json("POST", f"/api/rooms/{code}/start")
        self.assertEqual(st, 200)

        # Poll Slot A: first event = new_game, second event = your_turn
        qs1 = urllib.parse.urlencode({"slot": "A", "token": join_a["token"], "after_seq": 0, "timeout": 5})
        st, ev1 = self._http_json("GET", f"/api/rooms/{code}/poll?{qs1}")
        self.assertEqual(st, 200)
        self.assertEqual(ev1["type"], "new_game")

        qs2 = urllib.parse.urlencode({"slot": "A", "token": join_a["token"], "after_seq": ev1["seq"], "timeout": 5})
        st, ev2 = self._http_json("GET", f"/api/rooms/{code}/poll?{qs2}")
        self.assertEqual(st, 200)
        self.assertEqual(ev2["type"], "your_turn")
        turn_id = ev2["turn_id"]

        move_payload = {
            "token": join_a["token"],
            "turn_id": turn_id,
            "row": 7,
            "col": 7,
            "bot_time_ms": 12.5,
            "metrics": {"score": 100, "depth": 3},
        }
        # First submission -> accepted=True, duplicate=False
        st1, res1 = self._http_json("POST", f"/api/rooms/{code}/move", move_payload)
        self.assertEqual(st1, 200)
        self.assertTrue(res1["accepted"])
        self.assertFalse(res1["duplicate"])

        # Duplicate retry with same turn_id -> 200 OK, duplicate=True, board NOT modified twice!
        st2, res2 = self._http_json("POST", f"/api/rooms/{code}/move", move_payload)
        self.assertEqual(st2, 200)
        self.assertTrue(res2["accepted"])
        self.assertTrue(res2["duplicate"])

        # Give match worker a moment to apply move 1 and move to Slot B's turn
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            _, snap = self._http_json("GET", f"/api/rooms/{code}")
            if len(snap["current_game"]["moves"]) == 1:
                break
            time.sleep(0.03)
        self.assertEqual(len(snap["current_game"]["moves"]), 1)
        self.assertEqual(snap["current_game"]["next_stone"], "WHITE")

        # Cleanly stop room
        st, stopped = self._http_json("POST", f"/api/rooms/{code}/stop")
        self.assertEqual(st, 200)
        self.assertEqual(stopped["status"], "stopped")

    # ------------------------------------------------------------------
    # 6. Remote Opening Suite & Local bot_time_ms Timeout Enforcement
    # ------------------------------------------------------------------
    def test_remote_opening_suite_and_timeout_enforcement(self) -> None:
        # Part A: Remote match with opening_mode="suite" (White moves on turn 4)
        st, created = self._http_json(
            "POST",
            "/api/rooms",
            {
                "mode": "remote_bot_vs_bot",
                "games": 1,
                "swap_colors": False,
                "opening_mode": "suite",
                "time_limit_ms": 5000,
            },
        )
        self.assertEqual(st, 201)
        code = created["code"]
        bridge_script = str(_TOOLS_DIR / "bridge.py")

        proc_a = subprocess.Popen(
            [
                sys.executable, bridge_script,
                "--server", self.base_url, "--room", code,
                "--bot", sys.executable, "--args", f'"{self.mock_bot_path}" --row 2 --debug',
                "--name", "SuiteA", "--slot", "A", "--quiet", "--exit-after-match",
            ],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        proc_b = subprocess.Popen(
            [
                sys.executable, bridge_script,
                "--server", self.base_url, "--room", code,
                "--bot", sys.executable, "--args", f'"{self.mock_bot_path}" --row 12 --debug',
                "--name", "SuiteB", "--slot", "B", "--quiet", "--exit-after-match",
            ],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        try:
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                _, snap = self._http_json("GET", f"/api/rooms/{code}")
                if snap["slots"]["A"]["connected"] and snap["slots"]["B"]["connected"]:
                    break
                time.sleep(0.05)
            self._http_json("POST", f"/api/rooms/{code}/start")
            snap = self._wait_room_finished(code, timeout_s=20.0)
            self.assertEqual(snap["status"], "finished")
            g1 = snap["games"][0]
            self.assertEqual(g1["opening_name"], "D1-Hwawol")
            self.assertEqual(len(g1["opening_moves"]), 3)
            # Turn 4 must be WHITE (Slot B)
            self.assertEqual(g1["moves"][3]["color"], "WHITE")
            self.assertEqual(g1["moves"][3]["side"], "B")
            self.assertEqual(proc_a.wait(timeout=10.0), 0)
            self.assertEqual(proc_b.wait(timeout=10.0), 0)
        finally:
            for p in (proc_a, proc_b):
                if p.poll() is None:
                    p.terminate()
                    p.wait(timeout=2.0)
                if p.stdout:
                    p.stdout.close()
                if p.stderr:
                    p.stderr.close()

        # Part B: Server enforces time_limit_ms using pure local bot_time_ms
        st, created2 = self._http_json(
            "POST",
            "/api/rooms",
            {"mode": "remote_bot_vs_bot", "games": 1, "time_limit_ms": 2000},
        )
        self.assertEqual(st, 201)
        code2 = created2["code"]
        _, ja = self._http_json("POST", f"/api/rooms/{code2}/join", {"name": "SlowA", "slot": "A"})
        _, _jb = self._http_json("POST", f"/api/rooms/{code2}/join", {"name": "FastB", "slot": "B"})
        self._http_json("POST", f"/api/rooms/{code2}/start")

        qs1 = urllib.parse.urlencode({"slot": "A", "token": ja["token"], "after_seq": 0, "timeout": 5})
        _, ev1 = self._http_json("GET", f"/api/rooms/{code2}/poll?{qs1}")
        qs2 = urllib.parse.urlencode({"slot": "A", "token": ja["token"], "after_seq": ev1["seq"], "timeout": 5})
        _, ev2 = self._http_json("GET", f"/api/rooms/{code2}/poll?{qs2}")

        # Submit move with bot_time_ms = 2150.0 > 2000ms -> immediate TIMEOUT loss for A!
        st, _ = self._http_json(
            "POST",
            f"/api/rooms/{code2}/move",
            {
                "token": ja["token"],
                "turn_id": ev2["turn_id"],
                "row": 7,
                "col": 7,
                "bot_time_ms": 2150.0,
            },
        )
        self.assertEqual(st, 200)
        snap2 = self._wait_room_finished(code2, timeout_s=5.0)
        self.assertEqual(snap2["games"][0]["reason"], "TIMEOUT")
        self.assertEqual(snap2["games"][0]["winner"], "B")
        self.assertEqual(snap2["summary"]["bot_a"]["timeouts"], 1)

    def test_level_and_book_cli_flag_validation(self) -> None:
        from tools.server.engine import parse_bot_config, validate_local_bot_args

        ok, err = validate_local_bot_args(["--level", "5", "--no-book", "--debug"])
        self.assertTrue(ok, err)
        ok, err = validate_local_bot_args(["--level", "2", "--nodes", "1500"])
        self.assertTrue(ok, err)
        ok, _ = validate_local_bot_args(["--level", "0"])
        self.assertFalse(ok)
        ok, _ = validate_local_bot_args(["--level", "6"])
        self.assertFalse(ok)

        cfg = parse_bot_config(
            {"executable": "omok_bot.exe", "strategy": "level:3", "args": "--no-book", "debug": True},
            "BotA",
        )
        self.assertIsNotNone(cfg)
        assert cfg is not None
        self.assertEqual(cfg.args, ("--level", "3", "--no-book", "--debug"))
        self.assertIn("Lv.3", cfg.name)

    # ------------------------------------------------------------------
    # 7. Bot Upload, Direct Path Registration, and Extra bots/ Discovery
    # ------------------------------------------------------------------
    def test_upload_register_and_extra_bots_dir_discovery(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            upload_dir = tmp_path / "appdata_bots"
            exe_side_bots_dir = tmp_path / "exe_bots"
            exe_side_bots_dir.mkdir(parents=True, exist_ok=True)
            side_bot = exe_side_bots_dir / "side_custom_bot.exe"
            side_bot.write_bytes(b"MZ_FAKE_SIDE_BOT")

            direct_bot = tmp_path / "direct_bot.exe"
            direct_bot.write_bytes(b"MZ_FAKE_DIRECT_BOT")

            srv = create_server(
                host="127.0.0.1",
                port=0,
                repo_root=tmp_path / "empty_root",
                quiet=True,
                bots_upload_dir=upload_dir,
                extra_bot_dirs=[exe_side_bots_dir],
            )
            port = srv.server_address[1]
            base = f"http://127.0.0.1:{port}"
            th = threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
            th.start()
            try:
                def req_json(method: str, path: str, body: bytes | dict | None = None, headers: dict | None = None):
                    hdrs = dict(headers or {})
                    data = None
                    if isinstance(body, dict):
                        data = json.dumps(body).encode("utf-8")
                        hdrs.setdefault("Content-Type", "application/json")
                    elif isinstance(body, (bytes, bytearray)):
                        data = bytes(body)
                    r = urllib.request.Request(base + path, data=data, headers=hdrs, method=method)
                    try:
                        with urllib.request.urlopen(r, timeout=10.0) as resp:
                            return resp.status, json.loads(resp.read().decode("utf-8"))
                    except urllib.error.HTTPError as exc:
                        return exc.code, json.loads(exc.read().decode("utf-8"))

                # 1) Auto-discovers .exe placed in exe-beside bots/ directory
                st, info = req_json("GET", "/api/local-bots")
                self.assertEqual(st, 200)
                paths = [Path(e["path"]).resolve() for e in info["executables"]]
                self.assertIn(side_bot.resolve(), paths)
                self.assertEqual(Path(info["bots_dir"]).resolve(), upload_dir.resolve())

                # 2) Upload a custom .exe via browser-style raw binary POST
                st, up = req_json(
                    "POST",
                    "/api/upload-local-bot?filename=uploaded_bot.exe",
                    body=b"MZ_FAKE_UPLOADED_BOT",
                    headers={"Content-Type": "application/octet-stream"},
                )
                self.assertEqual(st, 200, up)
                self.assertTrue(up["uploaded"])
                saved_path = upload_dir / "uploaded_bot.exe"
                self.assertTrue(saved_path.is_file())
                self.assertEqual(saved_path.read_bytes(), b"MZ_FAKE_UPLOADED_BOT")

                # Uploaded bot now appears in /api/local-bots
                st, info2 = req_json("GET", "/api/local-bots")
                self.assertEqual(st, 200)
                paths2 = [Path(e["path"]).resolve() for e in info2["executables"]]
                self.assertIn(saved_path.resolve(), paths2)

                # 3) Upload validation: reject non-.exe and empty file
                st, bad_ext = req_json(
                    "POST",
                    "/api/upload-local-bot?filename=evil.bat",
                    body=b"echo hi",
                    headers={"Content-Type": "application/octet-stream"},
                )
                self.assertEqual(st, 400)
                self.assertIn("error", bad_ext)

                st, empty_res = req_json(
                    "POST",
                    "/api/upload-local-bot?filename=empty.exe",
                    body=b"",
                    headers={"Content-Type": "application/octet-stream"},
                )
                self.assertEqual(st, 400)
                self.assertIn("error", empty_res)

                # 4) Direct path registration & legacy /api/pick-local-bot (no tkinter!)
                st, reg = req_json("POST", "/api/register-local-bot", {"path": str(direct_bot)})
                self.assertEqual(st, 200, reg)
                self.assertEqual(Path(reg["path"]).resolve(), direct_bot.resolve())

                st, missing = req_json("POST", "/api/register-local-bot", {"path": str(tmp_path / "nope.exe")})
                self.assertEqual(st, 400)
                self.assertIn("error", missing)

                st, no_path = req_json("POST", "/api/pick-local-bot", {})
                self.assertEqual(st, 400)
                self.assertIn("error", no_path)

                # 5) Dynamic discovery: adding a new .exe after server startup is picked up
                late_bot = exe_side_bots_dir / "late_added_bot.exe"
                late_bot.write_bytes(b"MZ_LATE")
                st, info3 = req_json("GET", "/api/local-bots")
                self.assertEqual(st, 200)
                paths3 = [Path(e["path"]).resolve() for e in info3["executables"]]
                self.assertIn(late_bot.resolve(), paths3)
            finally:
                srv.shutdown_rooms()
                srv.shutdown()
                srv.server_close()
                th.join(timeout=2.0)

    # ------------------------------------------------------------------
    # 8. Embedded Bridge API: Two Local Servers + Built-in C++ Engine
    # ------------------------------------------------------------------
    @staticmethod
    def _http_json_url(
        base_url: str,
        method: str,
        path: str,
        payload: dict | None = None,
        timeout: float = 15.0,
    ) -> tuple[int, dict]:
        data = None
        headers = {}
        if payload is not None:
            data = json.dumps(payload).encode("utf-8")
            headers["Content-Type"] = "application/json"
        elif method.upper() == "POST":
            headers["Content-Type"] = "application/json"
        req = urllib.request.Request(base_url + path, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                raw = resp.read()
                return resp.status, json.loads(raw.decode("utf-8")) if raw else {}
        except urllib.error.HTTPError as exc:
            raw = exc.read()
            return exc.code, json.loads(raw.decode("utf-8")) if raw else {}

    def test_embedded_bridge_two_servers_full_game(self) -> None:
        # Locate built C++ engine (build/release/omok_bot.exe or fallback build artifact)
        engine_path: Path | None = None
        for rel in (
            "build/release/omok_bot.exe",
            "build/Release/omok_bot.exe",
            "build/debug/omok_bot.exe",
            "build/Debug/omok_bot.exe",
            "build/release/omok_bot",
        ):
            cand = _REPO_ROOT / rel
            if cand.is_file():
                engine_path = cand
                break
        if engine_path is None:
            self.skipTest("Built omok_bot executable not found under build/")

        # Spawn two additional local servers (simulating two Omok.exe launcher instances)
        # while self.server acts as the remote match host.
        client_a = create_server(host="127.0.0.1", port=0, repo_root=_REPO_ROOT, quiet=True)
        client_b = create_server(host="127.0.0.1", port=0, repo_root=_REPO_ROOT, quiet=True)
        url_a = f"http://127.0.0.1:{client_a.server_address[1]}"
        url_b = f"http://127.0.0.1:{client_b.server_address[1]}"
        t_a = threading.Thread(target=client_a.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
        t_b = threading.Thread(target=client_b.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
        t_a.start()
        t_b.start()

        try:
            # Verify /api/local-bots advertises embedded_bridge=True and discovers the built-in engine
            st, bots_info = self._http_json_url(url_a, "GET", "/api/local-bots")
            self.assertEqual(st, 200)
            self.assertTrue(bots_info.get("embedded_bridge"))
            self.assertGreaterEqual(len(bots_info.get("executables", [])), 1)

            # Initial bridge status is idle
            st, init_st = self._http_json_url(url_a, "GET", "/api/bridge/status")
            self.assertEqual(st, 200)
            self.assertFalse(init_st["running"])
            self.assertEqual(init_st["status"], "idle")

            # Host (self.server) creates a remote_bot_vs_bot room for 1 game
            st, created = self._http_json(
                "POST",
                "/api/rooms",
                {
                    "mode": "remote_bot_vs_bot",
                    "games": 1,
                    "swap_colors": False,
                    "opening_mode": "none",
                    "time_limit_ms": 5000,
                    "delay_ms": 0,
                },
            )
            self.assertEqual(st, 201)
            code = created["code"]

            # Client A & Client B join via embedded bridge API using default built-in engine + level=1
            st, start_a = self._http_json_url(
                url_a,
                "POST",
                "/api/bridge/start",
                {
                    "server_url": self.base_url,
                    "room_code": code,
                    "level": 1,
                    "name": "BuiltinLv1-A",
                    "slot": "A",
                },
            )
            self.assertEqual(st, 200, start_a)
            self.assertIn("--level", start_a["bot_args"])
            self.assertIn("1", start_a["bot_args"])

            # Starting a second time while running returns 409 Conflict
            st_dup, _ = self._http_json_url(
                url_a,
                "POST",
                "/api/bridge/start",
                {"server_url": self.base_url, "room_code": code, "level": 1},
            )
            self.assertEqual(st_dup, 409)

            st, start_b = self._http_json_url(
                url_b,
                "POST",
                "/api/bridge/start",
                {
                    "server_url": self.base_url,
                    "room_code": code,
                    "level": 1,
                    "name": "BuiltinLv1-B",
                    "slot": "B",
                },
            )
            self.assertEqual(st, 200, start_b)

            # Wait for both bridges to reach "waiting" state and connect to the host room
            deadline = time.monotonic() + 10.0
            while time.monotonic() < deadline:
                _, st_a = self._http_json_url(url_a, "GET", "/api/bridge/status")
                _, st_b = self._http_json_url(url_b, "GET", "/api/bridge/status")
                if st_a["status"] == "waiting" and st_b["status"] == "waiting":
                    break
                time.sleep(0.05)
            else:
                self.fail(f"Bridges failed to reach waiting state: A={st_a}, B={st_b}")

            self.assertEqual(st_a["status_label"], "대기")
            self.assertEqual(st_a["slot"], "A")
            self.assertEqual(st_b["slot"], "B")

            # Start the match on Host and wait for 1 full game to finish
            st, _ = self._http_json("POST", f"/api/rooms/{code}/start")
            self.assertEqual(st, 200)

            snap = self._wait_room_finished(code, timeout_s=45.0)
            self.assertEqual(snap["status"], "finished")
            self.assertEqual(len(snap["games"]), 1)
            g1 = snap["games"][0]
            self.assertIn(g1["reason"], ("FIVE_IN_A_ROW", "DRAW", "FORBIDDEN_BLACK"))
            self.assertGreaterEqual(len(g1["moves"]), 9)

            # Verify bridge status reflects played moves and returns to waiting for next round
            _, st_a_after = self._http_json_url(url_a, "GET", "/api/bridge/status")
            self.assertTrue(st_a_after["running"])
            self.assertGreaterEqual(st_a_after["moves_played"], 1)

            # Stop both bridges via API and verify clean shutdown & slot release
            st, stopped_a = self._http_json_url(url_a, "POST", "/api/bridge/stop")
            self.assertEqual(st, 200)
            self.assertFalse(stopped_a["running"])
            self.assertEqual(stopped_a["status"], "stopped")

            st, stopped_b = self._http_json_url(url_b, "POST", "/api/bridge/stop")
            self.assertEqual(st, 200)
            self.assertFalse(stopped_b["running"])

            _, room_after = self._http_json("GET", f"/api/rooms/{code}")
            self.assertFalse(room_after["slots"]["A"]["connected"])
            self.assertFalse(room_after["slots"]["B"]["connected"])
        finally:
            for srv, th in ((client_a, t_a), (client_b, t_b)):
                srv.shutdown_rooms()
                srv.shutdown()
                srv.server_close()
                th.join(timeout=3.0)

    def test_embedded_bridge_validation_and_error_states(self) -> None:
        # Validation errors on local server
        st, body = self._http_json("POST", "/api/bridge/start", {"server_url": "ftp://bad", "room_code": "ABCD"})
        self.assertEqual(st, 400)
        self.assertIn("http://", body["error"])

        st, body = self._http_json("POST", "/api/bridge/start", {"server_url": self.base_url, "room_code": "!"})
        self.assertEqual(st, 400)
        self.assertIn("방 코드", body["error"])

        st, body = self._http_json(
            "POST",
            "/api/bridge/start",
            {"server_url": self.base_url, "room_code": "ABCD", "level": 9},
        )
        self.assertEqual(st, 400)
        self.assertIn("레벨", body["error"])

        # Joining a non-existent room transitions to Korean error state
        st, started = self._http_json(
            "POST",
            "/api/bridge/start",
            {
                "server_url": self.base_url,
                "room_code": "ZZZZ",
                "bot": {
                    "executable": sys.executable,
                    "args": f'"{self.mock_bot_path}"',
                    "name": "ErrBot",
                },
            },
        )
        self.assertEqual(st, 200, started)
        deadline = time.monotonic() + 5.0
        cur = started
        while time.monotonic() < deadline:
            _, cur = self._http_json("GET", "/api/bridge/status")
            if not cur["running"] and cur["status"] == "error":
                break
            time.sleep(0.05)
        self.assertEqual(cur["status"], "error")
        self.assertEqual(cur["status_label"], "오류")
        self.assertIn("찾을 수 없습니다", cur["message"])
        self.assertIn("찾을 수 없습니다", cur["last_error"])

        # remote_only server rejects embedded bridge endpoints with 403
        remote_srv = create_server(host="127.0.0.1", port=0, remote_only=True, quiet=True)
        r_url = f"http://127.0.0.1:{remote_srv.server_address[1]}"
        r_th = threading.Thread(target=remote_srv.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
        r_th.start()
        try:
            st, info = self._http_json_url(r_url, "GET", "/api/local-bots")
            self.assertEqual(st, 200)
            self.assertFalse(info["embedded_bridge"])

            st, _ = self._http_json_url(r_url, "GET", "/api/bridge/status")
            self.assertEqual(st, 403)
            st, _ = self._http_json_url(
                r_url,
                "POST",
                "/api/bridge/start",
                {"server_url": self.base_url, "room_code": "ABCD"},
            )
            self.assertEqual(st, 403)
            st, _ = self._http_json_url(r_url, "POST", "/api/bridge/stop")
            self.assertEqual(st, 403)
        finally:
            remote_srv.shutdown_rooms()
            remote_srv.shutdown()
            remote_srv.server_close()
            r_th.join(timeout=2.0)

    def test_remote_only_controls_require_room_owner(self) -> None:
        with create_server(port=0, remote_only=True, quiet=True) as server:
            base = f"http://127.0.0.1:{server.server_address[1]}"
            th = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
            th.start()
            headers = {"X-Forwarded-For": "198.51.100.8"}

            def request(method, path, body=None):
                return self._http_raw_url(base, method, path, body, headers=headers)

            try:
                st, _, raw = request("POST", "/api/rooms", {"mode": "remote_bot_vs_bot"})
                self.assertEqual(st, 201)
                created = json.loads(raw)
                token = created["owner_token"]
                self.assertTrue(token)
                code = created["code"]
                room = f"/api/rooms/{code}"
                self.assertNotIn(token, json.dumps(created["room"]))
                for path in (room, f"/join/{code}", f"/launch/{code}.bat"):
                    st, _, raw = request("GET", path)
                    self.assertEqual(st, 200)
                    self.assertNotIn(token.encode(), raw)

                bot_tokens = []
                for slot in ("A", "B"):
                    st, _, raw = request("POST", f"{room}/join", {"name": slot, "slot": slot})
                    self.assertEqual(st, 200)
                    self.assertNotIn(token.encode(), raw)
                    bot_tokens.append(json.loads(raw)["token"])

                for action, expected_status in (("start", "running"), ("stop", "stopped")):
                    for unauthorized in ({}, {"owner_token": code}, {"owner_token": bot_tokens[0]}):
                        st, _, _ = request("POST", f"{room}/{action}", unauthorized)
                        self.assertEqual(st, 403)
                    st, _, raw = request("POST", f"{room}/{action}", {"owner_token": token})
                    self.assertEqual(st, 200)
                    self.assertEqual(json.loads(raw)["status"], expected_status)
                    self.assertNotIn(token.encode(), raw)
            finally:
                server.shutdown_rooms()
                server.shutdown()
                th.join(timeout=2.0)

    def _http_raw_url(
        self,
        base_url: str,
        method: str,
        path: str,
        payload: dict | bytes | None = None,
        headers: dict[str, str] | None = None,
        timeout: float = 10.0,
    ) -> tuple[int, dict[str, str], bytes]:
        url = base_url + path
        req_headers = dict(headers or {})
        data: bytes | None = None
        if isinstance(payload, bytes):
            data = payload
        elif payload is not None:
            data = json.dumps(payload).encode("utf-8")
            req_headers.setdefault("Content-Type", "application/json")
        req = urllib.request.Request(url, data=data, headers=req_headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                return resp.status, dict(resp.headers.items()), resp.read()
        except urllib.error.HTTPError as exc:
            return exc.code, dict(exc.headers.items()), exc.read()

    @mock.patch("tools.launcher.tunnel.verify_cloudflared", return_value=(True, ""))
    def test_tunnel_fake_stderr_lifecycle_and_error_states(self, _verifier) -> None:
        from tools.launcher.tunnel import CloudflareTunnelManager

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fake_bin = td_path / "cloudflared.exe"
            fake_bin.write_bytes(b"placeholder")

            ok_script = td_path / "fake_cloudflared_ok.py"
            ok_script.write_text(
                "import sys, time\n"
                "sys.stderr.write('2026-12-02T03:00:00Z INF Requesting new quick Tunnel...\\n')\n"
                "sys.stderr.write('2026-12-02T03:00:01Z INF | https://fake-omok-room.trycloudflare.com |\\n')\n"
                "sys.stderr.flush()\n"
                "time.sleep(30)\n",
                encoding="utf-8",
            )
            fw_script = td_path / "fake_cloudflared_fw.py"
            fw_script.write_text(
                "import sys\n"
                "sys.stderr.write('ERR failed to request quick tunnel: dial tcp 198.41.192.7:443: i/o timeout\\n')\n"
                "sys.stderr.flush()\n"
                "sys.exit(1)\n",
                encoding="utf-8",
            )

            mgr = CloudflareTunnelManager(
                binary_path=fake_bin,
                command_factory=lambda _bin, _port: [sys.executable, str(ok_script)],
                startup_timeout_s=5.0,
            )
            srv = create_server(host="127.0.0.1", port=0, quiet=True, tunnel_manager=mgr)
            url = f"http://127.0.0.1:{srv.server_address[1]}"
            th = threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
            th.start()
            try:
                st, body = self._http_json_url(url, "GET", "/api/tunnel/status")
                self.assertEqual(st, 200)
                self.assertEqual(body["status"], "idle")

                st, _ = self._http_json_url(url, "POST", "/api/tunnel/start", {})
                self.assertEqual(st, 200)

                deadline = time.monotonic() + 5.0
                cur = {}
                while time.monotonic() < deadline:
                    _, cur = self._http_json_url(url, "GET", "/api/tunnel/status")
                    if cur.get("status") == "running":
                        break
                    time.sleep(0.05)
                self.assertEqual(cur.get("status"), "running", cur)
                self.assertEqual(cur.get("public_url"), "https://fake-omok-room.trycloudflare.com")
                self.assertTrue(cur.get("active"))

                st, stopped = self._http_json_url(url, "POST", "/api/tunnel/stop", {})
                self.assertEqual(st, 200)
                self.assertEqual(stopped["status"], "idle")
                self.assertEqual(stopped["public_url"], "")
            finally:
                srv.shutdown_rooms()
                srv.shutdown()
                srv.server_close()
                th.join(timeout=2.0)

            # Firewall-blocked error classification through manager
            mgr_fw = CloudflareTunnelManager(
                binary_path=fake_bin,
                command_factory=lambda _bin, _port: [sys.executable, str(fw_script)],
                startup_timeout_s=5.0,
            )
            try:
                st, _ = mgr_fw.start(8000)
                self.assertEqual(st, 200)
                deadline = time.monotonic() + 5.0
                snap = mgr_fw.status()
                while time.monotonic() < deadline and snap["status"] != "error":
                    time.sleep(0.05)
                    snap = mgr_fw.status()
                self.assertEqual(snap["status"], "error")
                self.assertEqual(snap["error_code"], "firewall_blocked")
                self.assertIn("방화벽", snap["error"])
            finally:
                mgr_fw.shutdown()

    def test_public_tunnel_security_headers_403_and_allowlist(self) -> None:
        # Create one remote room and one local human_vs_bot room from direct loopback
        st, remote_created = self._http_json("POST", "/api/rooms", {"mode": "remote_bot_vs_bot", "games": 1})
        self.assertEqual(st, 201)
        remote_code = remote_created["code"]

        st, local_created = self._http_json(
            "POST",
            "/api/rooms",
            {
                "mode": "human_vs_bot",
                "games": 1,
                "bot_b": {"executable": sys.executable, "args": f'"{self.mock_bot_path}"', "name": "LocalB"},
            },
        )
        self.assertEqual(st, 201)
        local_code = local_created["code"]

        cf_hdrs = {"CF-Connecting-IP": "198.51.100.7", "Host": "demo-room.trycloudflare.com"}
        xff_hdrs = {"X-Forwarded-For": "198.51.100.8"}

        # 1) Allowed public/remote endpoints
        st, _h, raw = self._http_raw_url(self.base_url, "GET", "/", headers=cf_hdrs)
        self.assertEqual(st, 200)
        self.assertNotIn(b"/api/heartbeat", raw)

        st, _h, _raw = self._http_raw_url(self.base_url, "GET", "/bridge.py", headers=cf_hdrs)
        self.assertEqual(st, 200)

        st, _h, bat_raw = self._http_raw_url(self.base_url, "GET", f"/launch/{remote_code}.bat", headers=cf_hdrs)
        self.assertEqual(st, 200)
        self.assertIn(b"https://demo-room.trycloudflare.com", bat_raw)

        st, _h, _raw = self._http_raw_url(self.base_url, "GET", f"/api/rooms/{remote_code}", headers=cf_hdrs)
        self.assertEqual(st, 200)

        st, _h, join_raw = self._http_raw_url(
            self.base_url,
            "POST",
            f"/api/rooms/{remote_code}/join",
            payload={"name": "FriendBot", "slot": "A"},
            headers=cf_hdrs,
        )
        self.assertEqual(st, 200)
        token = json.loads(join_raw.decode("utf-8"))["token"]

        st, _h, _raw = self._http_raw_url(
            self.base_url,
            "POST",
            f"/api/rooms/{remote_code}/leave",
            payload={"token": token},
            headers=cf_hdrs,
        )
        self.assertEqual(st, 200)

        st, _h, _raw = self._http_raw_url(
            self.base_url,
            "POST",
            "/api/forbidden",
            payload={"moves": [[7, 7]]},
            headers=cf_hdrs,
        )
        self.assertEqual(st, 200)

        # 2) Sensitive APIs must ALL return 403 for CF-Connecting-IP and X-Forwarded-For
        blocked_requests = [
            ("GET", "/api/local-bots", None),
            ("POST", "/api/upload-local-bot?filename=evil.exe", b"MZ" + b"\x00" * 64),
            ("POST", "/api/register-local-bot", {"path": sys.executable}),
            ("POST", "/api/pick-local-bot", {"path": sys.executable}),
            ("GET", "/api/bridge/status", None),
            ("POST", "/api/bridge/start", {"server_url": self.base_url, "room_code": remote_code}),
            ("POST", "/api/bridge/stop", {}),
            ("GET", "/api/tunnel/status", None),
            ("POST", "/api/tunnel/start", {}),
            ("POST", "/api/tunnel/stop", {}),
            ("GET", "/api/heartbeat", None),
            ("GET", "/experiments", None),
            ("GET", "/api/experiments", None),
            ("POST", "/api/rooms", {"mode": "human_vs_bot", "games": 1}),
            ("POST", "/api/rooms", {"mode": "local_bot_vs_bot", "games": 1}),
            ("POST", "/api/rooms", {"mode": "remote_bot_vs_bot", "games": 1}),
            ("GET", f"/api/rooms/{local_code}", None),
            ("POST", f"/api/rooms/{remote_code}/start", {}),
            ("POST", f"/api/rooms/{remote_code}/stop", {}),
            ("POST", f"/api/rooms/{local_code}/human-move", {"row": 7, "col": 7}),
            ("POST", f"/api/rooms/{local_code}/undo", {}),
            ("POST", f"/api/rooms/{local_code}/branch-human", {"ply": 0}),
        ]
        for idx, (method, path, payload) in enumerate(blocked_requests):
            hdr = cf_hdrs if (idx % 2 == 0) else xff_hdrs
            # Use unique IP per check so we test 403, not 429
            hdr = dict(hdr)
            if "CF-Connecting-IP" in hdr:
                hdr["CF-Connecting-IP"] = f"198.51.100.{20 + idx}"
            else:
                hdr["X-Forwarded-For"] = f"198.51.100.{20 + idx}"
            st, _h, raw = self._http_raw_url(self.base_url, method, path, payload=payload, headers=hdr)
            self.assertEqual(st, 403, f"Expected 403 for {method} {path}, got {st}: {raw!r}")

    def test_public_rate_limiting_and_room_idle_expiration(self) -> None:
        srv = create_server(
            host="127.0.0.1",
            port=0,
            quiet=True,
            rate_limit_capacity=4.0,
            rate_limit_refill=0.1,
            room_idle_timeout_s=0.35,
        )
        url = f"http://127.0.0.1:{srv.server_address[1]}"
        th = threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
        th.start()
        try:
            # 1) Rate limit triggers 429 on rapid room-code probes from a tunneled IP
            attacker_hdr = {"CF-Connecting-IP": "203.0.113.55"}
            statuses = []
            last_hdrs: dict[str, str] = {}
            for i in range(6):
                st, hdrs, _raw = self._http_raw_url(url, "GET", f"/api/rooms/ZZ{i:02d}", headers=attacker_hdr)
                statuses.append(st)
                last_hdrs = hdrs
            self.assertIn(429, statuses, f"Expected 429 in {statuses}")
            self.assertIn("Retry-After", last_hdrs)

            # A different IP is not rate-limited
            other_hdr = {"CF-Connecting-IP": "203.0.113.56"}
            st_other, _h, _raw = self._http_raw_url(url, "GET", "/", headers=other_hdr)
            self.assertEqual(st_other, 200)

            # 2) Inactive room expires after room_idle_timeout_s
            st, created = self._http_json_url(url, "POST", "/api/rooms", {"mode": "remote_bot_vs_bot", "games": 1})
            self.assertEqual(st, 201)
            code = created["code"]

            st_ok, _ = self._http_json_url(url, "GET", f"/api/rooms/{code}")
            self.assertEqual(st_ok, 200)

            time.sleep(0.45)
            st_exp, _ = self._http_json_url(url, "GET", f"/api/rooms/{code}")
            self.assertEqual(st_exp, 404)
        finally:
            srv.shutdown_rooms()
            srv.shutdown()
            srv.server_close()
            th.join(timeout=2.0)


class ReviewIntegrationTests(unittest.TestCase):
    def test_stub_analysis_progress_results_and_tunnel_denial(self):
        from tools.review import ReviewJobs
        source = '''
import json, sys
from pathlib import Path
import time
first = int(sys.argv[sys.argv.index("--analyze-from") + 1])
assert sys.argv[sys.argv.index("--nodes") + 1] == "100000"
assert sys.argv[sys.argv.index("--threads") + 1] == "1"
moves=json.loads(sys.stdin.readline())['moves']
if first == 0:
    gate = Path(sys.argv[1])
    while not gate.exists():
        time.sleep(.01)
for i in range(first, len(moves)):
 m = moves[i]
 print(json.dumps(dict(ply=i,side='B' if i%2==0 else 'W',played=m,best=m,top=[dict(move=m,score=0)],score_before=0,score_played=0,forced='none',forced_len=0,played_allows_forced_loss=False,played_missed_forced_win=False,book=i==0)),flush=True)
print('{"done":true}',flush=True)
'''
        with tempfile.TemporaryDirectory() as td:
            stub = Path(td)/'analyze.py'
            stub.write_text(source, encoding='utf-8')
            gate = Path(td) / "release-first-ply"
            server = create_server(port=0, quiet=True, bots_upload_dir=Path(td)/'bots', extra_bot_dirs=[])
            with mock.patch("tools.review.available_cores", return_value=3):
                server.reviews = ReviewJobs([sys.executable, str(stub), str(gate)])
            th = threading.Thread(target=server.serve_forever, daemon=True)
            th.start()
            base = 'http://127.0.0.1:' + str(server.server_address[1])
            def request(path, payload=None, headers=None):
                req = urllib.request.Request(base+path, data=json.dumps(payload).encode() if payload is not None else None, headers={'Content-Type':'application/json', **(headers or {})})
                with urllib.request.urlopen(req, timeout=3) as response:
                    return json.load(response)
            try:
                job = request('/api/review', {'moves':[[7,7],[7,8],[-1,-1]]})
                self.assertEqual(job['total'], 2)
                self.assertEqual(job['completed'], len(job['moves']))
                # The second process finishes while the first cannot publish.
                with server.reviews.cv:
                    self.assertTrue(server.reviews.cv.wait_for(lambda: bool(server.reviews._cache), timeout=30))
                waiting = request('/api/review/'+job['id'])
                self.assertEqual((waiting['status'], waiting['completed'], waiting['moves']), ('running', 0, []))
                gate.touch()
                deadline = time.monotonic()+30
                while job['status'] == 'running' and time.monotonic() < deadline:
                    time.sleep(.02)
                    job = request('/api/review/'+job['id'])
                    self.assertEqual([row['ply'] for row in job['moves']], list(range(job['completed'])))
                self.assertEqual(job['status'], 'done', job)
                self.assertEqual(job['progress'], 1)
                self.assertEqual(job['summary']['B']['accuracy'], 100)
                self.assertEqual(job['moves'][0]['classification'], 'book')
                for path, body in [('/api/review', {'moves':[[7,7]]}), ('/api/review/'+job['id'], None)]:
                    with self.assertRaises(urllib.error.HTTPError) as cm:
                        request(path, body, {'CF-Connecting-IP':'203.0.113.1'})
                    self.assertEqual(cm.exception.code, 403)
                with self.assertRaises(urllib.error.HTTPError) as cm:
                    request('/api/review', {'moves':[[7,7],[7,7]]})
                self.assertEqual(cm.exception.code, 400)
            finally:
                server.shutdown_rooms()
                server.shutdown()
                server.server_close()
                th.join(timeout=2)

    def test_timeout_reason_survives_and_preanalysis_is_opt_in(self):
        with tempfile.TemporaryDirectory() as td:
            folder = Path(td)
            bot = folder / "timeout.py"
            bot.write_text("import sys, time\nsys.stdin.readline()\ntime.sleep(60)\n", encoding="utf-8")
            server = create_server(port=0, quiet=True, bots_upload_dir=folder / "bots",
                                   trusted_executables=[sys.executable])
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            base = f"http://127.0.0.1:{server.server_port}"
            req = MatchServerIntegrationTests._http_json_url
            try:
                st, created = req(base, "POST", "/api/rooms", {
                    "mode": "human_vs_bot", "human_color": "BLACK", "time_limit_ms": 50,
                    "bot_b": {"executable": sys.executable, "args": [str(bot)]}, "auto_analyze": True,
                })
                self.assertEqual(st, 201, created)
                room = f"/api/rooms/{created['code']}"
                with mock.patch.object(server.reviews, "preanalyze") as pre:
                    st, result = req(base, "POST", room + "/auto-analysis", {"enabled": True})
                    self.assertEqual((st, result), (200, {"enabled": False}))
                    st, started = req(base, "POST", room + "/start", {})
                    self.assertEqual(st, 200, started)
                    st, finished = req(base, "POST", room + "/human-move", {"row": 7, "col": 7})
                    self.assertEqual(st, 200, finished)
                    pre.assert_not_called()
                game = finished["current_game"]
                self.assertEqual(game["reason"], "TIMEOUT")
                self.assertEqual([[m["row"], m["col"]] for m in game["moves"]], [[7, 7], [-1, -1]])
            finally:
                server.shutdown_rooms()
                server.shutdown()
                server.server_close()
                thread.join(timeout=2)

    def test_live_review_cancels_on_toggle_undo_resign_and_rematch(self):
        with tempfile.TemporaryDirectory() as td:
            folder = Path(td)
            bot = folder / "play.py"
            bot.write_text(MOCK_BOT_SOURCE, encoding="utf-8")
            server = create_server(port=0, quiet=True, bots_upload_dir=folder / "bots",
                                   trusted_executables=[sys.executable], pre_analyze=True)
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            base = f"http://127.0.0.1:{server.server_port}"
            req = MatchServerIntegrationTests._http_json_url
            try:
                with (mock.patch.object(server.reviews, "preanalyze") as pre,
                      mock.patch.object(server.reviews, "cancel_live") as cancel):
                    st, created = req(base, "POST", "/api/rooms", {
                        "mode": "human_vs_bot", "human_color": "BLACK", "auto_analyze": False,
                        "bot_b": {"executable": sys.executable, "args": [str(bot)]},
                    })
                    self.assertEqual(st, 201, created)
                    code = created["code"]
                    room = f"/api/rooms/{code}"
                    self.assertEqual(req(base, "POST", room + "/start", {})[0], 200)
                    self.assertEqual(req(base, "POST", room + "/human-move", {"row": 7, "col": 7})[0], 200)
                    pre.assert_not_called()
                    self.assertEqual(req(base, "POST", room + "/auto-analysis", {"enabled": True}),
                                     (200, {"enabled": True}))
                    pre.assert_called_once_with(code, [[7, 7], [8, 3]])
                    pre.reset_mock()
                    cancel.reset_mock()
                    self.assertEqual(req(base, "POST", room + "/undo", {})[0], 200)
                    cancel.assert_called_once_with(code)
                    pre.assert_not_called()
                    self.assertEqual(req(base, "POST", room + "/human-move", {"row": 6, "col": 7})[0], 200)
                    pre.assert_called_once_with(code, [[6, 7], [8, 3]])
                    cancel.reset_mock()
                    self.assertEqual(req(base, "POST", room + "/stop", {})[0], 200)
                    cancel.assert_called_once_with(code)
                    cancel.reset_mock()
                    self.assertEqual(req(base, "POST", room + "/start", {})[0], 200)
                    cancel.assert_called_once_with(code)
                    pre.reset_mock()
                    cancel.reset_mock()
                    self.assertEqual(req(base, "POST", room + "/auto-analysis", {"enabled": False}),
                                     (200, {"enabled": False}))
                    cancel.assert_called_once_with(code)
                    self.assertEqual(req(base, "POST", room + "/human-move", {"row": 5, "col": 7})[0], 200)
                    pre.assert_not_called()
            finally:
                server.shutdown_rooms()
                server.shutdown()
                server.server_close()
                thread.join(timeout=2)

    def test_app_icon_is_served_for_the_window_and_favicon(self):
        with tempfile.TemporaryDirectory() as td:
            server = create_server(port=0, quiet=True, bots_upload_dir=Path(td)/'bots', extra_bot_dirs=[])
            th = threading.Thread(target=server.serve_forever, daemon=True)
            th.start()
            try:
                url = 'http://127.0.0.1:' + str(server.server_address[1])
                with urllib.request.urlopen(url + '/omok.svg', timeout=3) as response:
                    self.assertEqual(response.headers['Content-Type'], 'image/svg+xml')
                    self.assertIn(b'<svg', response.read())
                with urllib.request.urlopen(url + '/', timeout=3) as response:
                    self.assertIn(b'href="/omok.svg"', response.read())
            finally:
                server.shutdown_rooms()
                server.shutdown()
                server.server_close()
                th.join(timeout=2)


class StrengthAndAdaptiveServerTests(unittest.TestCase):
    def test_strength_flags_and_adaptive_api(self) -> None:
        from tools.server.engine import parse_bot_config, validate_local_bot_args

        ok, err = validate_local_bot_args(["--strength", "45", "--seed", "12345", "--no-ponder"])
        self.assertTrue(ok, err)
        ok_bad, _ = validate_local_bot_args(["--strength", "101"])
        self.assertFalse(ok_bad)

        cfg_s = parse_bot_config({"executable": "omok_bot.exe", "strategy": "strength:42"}, "Bot")
        self.assertIsNotNone(cfg_s)
        assert cfg_s is not None
        self.assertEqual(cfg_s.args[:2], ("--strength", "42"))

        cfg_r = parse_bot_config({"executable": "omok_bot.exe", "strategy": "rating:720"}, "Bot")
        self.assertIsNotNone(cfg_r)
        assert cfg_r is not None
        self.assertEqual(cfg_r.args[0], "--strength")
        self.assertTrue(0 <= int(cfg_r.args[1]) <= 100)

        with tempfile.TemporaryDirectory() as td:
            server = create_server(port=0, quiet=True, bots_upload_dir=Path(td) / "bots", extra_bot_dirs=[])
            th = threading.Thread(target=server.serve_forever, daemon=True)
            th.start()
            base = "http://127.0.0.1:" + str(server.server_address[1])

            def req_json(method: str, path: str, payload: Any = None) -> tuple[int, dict[str, Any]]:
                data = json.dumps(payload).encode("utf-8") if payload is not None else None
                headers = {"Content-Type": "application/json"} if data is not None else {}
                req = urllib.request.Request(base + path, data=data, headers=headers, method=method)
                with urllib.request.urlopen(req, timeout=5) as resp:
                    return resp.status, json.load(resp)

            try:
                st, bots_info = req_json("GET", "/api/local-bots")
                self.assertEqual(st, 200)
                self.assertIn("ladder", bots_info)
                self.assertEqual(len(bots_info["ladder"]["levels"]), 5)
                self.assertIn("adaptive", bots_info)

                st, ad0 = req_json("GET", "/api/adaptive")
                self.assertEqual(st, 200)
                self.assertEqual(ad0["games"], 0)

                st, ad1 = req_json("POST", "/api/adaptive", {"strength": 40})
                self.assertEqual(st, 200)
                self.assertEqual(ad1["strength"], 40)

                # Simulate human win -> adaptive strength increases; human loss -> decreases.
                ad_win = server.room_manager.record_adaptive_result(True, 40)
                self.assertGreater(ad_win["strength"], 40)
                self.assertEqual(ad_win["wins"], 1)

                ad_loss = server.room_manager.record_adaptive_result(False, ad_win["strength"])
                self.assertLess(ad_loss["strength"], ad_win["strength"])
                self.assertEqual(ad_loss["losses"], 1)

                st, ad_reset = req_json("POST", "/api/adaptive", {"reset": True})
                self.assertEqual(st, 200)
                self.assertEqual(ad_reset["games"], 0)
            finally:
                server.shutdown_rooms()
                server.shutdown()
                server.server_close()
                th.join(timeout=2)


class SecurityAndPackagingTests(unittest.TestCase):
    def test_csrf_guards_and_content_type_on_local_posts(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            dummy_exe = td_path / "dummy.exe"
            dummy_exe.write_bytes(b"MZ" + b"\x00" * 64)
            srv = create_server(
                host="127.0.0.1",
                port=0,
                repo_root=td_path,
                quiet=True,
                bots_upload_dir=td_path / "bots",
                extra_bot_dirs=[],
            )
            port = srv.server_address[1]
            base = f"http://127.0.0.1:{port}"
            th = threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
            th.start()

            def post_raw(path: str, data: bytes, headers: dict[str, str]) -> int:
                req = urllib.request.Request(base + path, data=data, headers=headers, method="POST")
                try:
                    with urllib.request.urlopen(req, timeout=5) as resp:
                        return resp.status
                except urllib.error.HTTPError as exc:
                    return exc.code

            try:
                body = json.dumps({"path": str(dummy_exe)}).encode("utf-8")
                # 1) Cross-site Origin blocked (403)
                self.assertEqual(
                    post_raw(
                        "/api/register-local-bot",
                        body,
                        {"Content-Type": "application/json", "Origin": "https://evil.example"},
                    ),
                    403,
                )
                # 2) Different localhost port Origin blocked (403)
                self.assertEqual(
                    post_raw(
                        "/api/register-local-bot",
                        body,
                        {"Content-Type": "application/json", "Origin": f"http://127.0.0.1:{port + 1}"},
                    ),
                    403,
                )
                # 3) Sec-Fetch-Site: cross-site blocked (403)
                self.assertEqual(
                    post_raw(
                        "/api/register-local-bot",
                        body,
                        {"Content-Type": "application/json", "Sec-Fetch-Site": "cross-site"},
                    ),
                    403,
                )
                # 4) text/plain Content-Type blocked (415) on JSON endpoint
                self.assertEqual(
                    post_raw(
                        "/api/register-local-bot",
                        body,
                        {"Content-Type": "text/plain"},
                    ),
                    415,
                )
                # 5) Upload endpoint rejects cross-site Origin (403) and text/plain (415)
                self.assertEqual(
                    post_raw(
                        "/api/upload-local-bot?filename=ok.exe",
                        b"MZ1234",
                        {"Content-Type": "application/octet-stream", "Origin": "https://evil.example"},
                    ),
                    403,
                )
                self.assertEqual(
                    post_raw(
                        "/api/upload-local-bot?filename=ok.exe",
                        b"MZ1234",
                        {"Content-Type": "text/plain"},
                    ),
                    415,
                )
                # 6) Exact same-origin localhost/127.0.0.1 + application/json allowed (200)
                self.assertEqual(
                    post_raw(
                        "/api/register-local-bot",
                        body,
                        {
                            "Content-Type": "application/json",
                            "Origin": f"http://127.0.0.1:{port}",
                            "Sec-Fetch-Site": "same-origin",
                        },
                    ),
                    200,
                )
                self.assertEqual(
                    post_raw(
                        "/api/register-local-bot",
                        body,
                        {
                            "Content-Type": "application/json",
                            "Origin": f"http://localhost:{port}",
                            "Sec-Fetch-Site": "same-origin",
                        },
                    ),
                    200,
                )
                # 7) /api/forbidden rejects >225 moves (400)
                too_many = json.dumps({"moves": [[0, 0]] * 226}).encode("utf-8")
                self.assertEqual(
                    post_raw("/api/forbidden", too_many, {"Content-Type": "application/json"}),
                    400,
                )
            finally:
                srv.shutdown_rooms()
                srv.shutdown()
                srv.server_close()
                th.join(timeout=2)

    def test_resolve_review_engine_packaged_fallback_and_client_ip_and_sanitize(self) -> None:
        from tools.server.app import OmokRequestHandler, resolve_review_engine, sanitize_bot_filename
        from tools.server.engine import load_ladder_data, validate_local_bot_args

        # The desktop launcher stages the engine directly under repo_root.
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            staged = td_path / "omok_bot.exe"
            staged.write_bytes(b"MZ")
            self.assertEqual(resolve_review_engine(td_path).resolve(), staged.resolve())

            srv = create_server(
                host="127.0.0.1",
                port=0,
                repo_root=td_path,
                quiet=True,
                bots_upload_dir=td_path / "bots",
                extra_bot_dirs=[],
            )
            try:
                self.assertEqual(Path(srv.reviews.command[0]).resolve(), staged.resolve())
            finally:
                srv.shutdown_rooms()
                srv.server_close()

        for flag, low, high in (
            ("--threads", 1, 64),
            ("--tt-mb", 1, 1024),
            ("--time-ms", 50, 30000),
            ("--soft-time-ms", 10, 30000),
            ("--level", 1, 5),
            ("--strength", 0, 100),
            ("--nodes", 0, 1_000_000_000),
            ("--seed", 0, (1 << 64) - 1),
        ):
            with self.subTest(flag=flag):
                self.assertTrue(validate_local_bot_args([flag, str(low), "--no-ponder"])[0])
                self.assertTrue(validate_local_bot_args([flag, str(high)])[0])
                for args in ([flag, str(low - 1)], [flag, str(high + 1)], [f"{flag}={low}"],
                             [flag, f"+{low}"], [flag, "1_0"], [flag, "１"]):
                    self.assertFalse(validate_local_bot_args(args)[0], args)
        self.assertTrue(validate_local_bot_args(["--strategy", "vcf"])[0])
        self.assertFalse(validate_local_bot_args(["--strategy", "undefined"])[0])

        # Windows reserved device names cannot be uploaded.
        for bad in ("CON.exe", "con.exe", "NUL.exe", "AUX.exe", "PRN.exe", "COM1.exe", "LPT9.exe", "con.extra.exe"):
            self.assertIsNone(sanitize_bot_filename(bad), bad)
        self.assertEqual(sanitize_bot_filename("my_bot.exe"), "my_bot.exe")

        # Proxy headers are only trusted from loopback peers.
        fake_lan = OmokRequestHandler.__new__(OmokRequestHandler)
        fake_lan.client_address = ("192.168.1.42", 55555)
        fake_lan.headers = {"CF-Connecting-IP": "1.2.3.4", "X-Forwarded-For": "5.6.7.8"}
        self.assertEqual(fake_lan._client_ip(), "192.168.1.42")

        fake_tunnel = OmokRequestHandler.__new__(OmokRequestHandler)
        fake_tunnel.client_address = ("127.0.0.1", 55556)
        fake_tunnel.headers = {"CF-Connecting-IP": "203.0.113.9"}
        self.assertEqual(fake_tunnel._client_ip(), "203.0.113.9")

        # Use the tracked ladder even when repo_root is a different directory.
        ladder = load_ladder_data(Path(tempfile.gettempdir()))
        self.assertEqual(ladder["source"], "ladder_ratings.json")
        self.assertEqual(len(ladder["levels"]), 5)


if __name__ == "__main__":
    unittest.main()
