#!/usr/bin/env python3
"""0-Install Remote Omok Bot Bridge (100% Python Standard Library).

Download this single file and connect any local Renju/Omok bot executable to a
remote match server without installing any third-party packages:

    python bridge.py --server http://localhost:8000 --room A3K9 --bot ./omok_bot.exe --name "MyBot"

Features:
- Pure Python 3.10+ standard library (zero pip dependencies)
- HTTP Long Polling (15s server hold, automatic reconnect & backoff)
- Strict turn_id idempotency (network retries never double-submit or desync the bot)
- Fresh bot subprocess per game with reliable Windows process termination
- Pure local bot_time_ms measurement separated from network RTT
- Supports both `COMP, r, c` and `COM: r, c` protocols + `--debug` stderr JSON telemetry
- Supports `--opening` when requested by the server (disable with --no-opening-flag)
"""

from __future__ import annotations

import argparse
from collections import deque
import json
import os
from pathlib import Path
import queue
import re
import shlex
import signal
import subprocess
import sys
import threading
import time
from typing import Any, Optional
import urllib.error
import urllib.parse
import urllib.request


# Accepts "COMP, 7, 7", "COM: 7, 7", "COMP: 7, 7", "COM, 7, 7" (case-insensitive)
_MOVE_LINE_RE = re.compile(
    r"^\s*COMP?\s*[,:]\s*(-?\d+)\s*,\s*(-?\d+)\s*$",
    re.IGNORECASE,
)


def parse_bot_move(line: str) -> Optional[tuple[int, int]]:
    """Parse a bot move line (`COMP, r, c` or `COM: r, c`)."""
    match = _MOVE_LINE_RE.match(line)
    if not match:
        return None
    return (int(match.group(1)), int(match.group(2)))


def split_cli_args(arg_string: str) -> list[str]:
    """Split extra CLI arguments while preserving Windows backslashes."""
    text = arg_string.strip()
    if not text:
        return []
    tokens = shlex.split(text, posix=False)
    cleaned: list[str] = []
    for tok in tokens:
        if len(tok) >= 2 and tok[0] == tok[-1] and tok[0] in ('"', "'"):
            cleaned.append(tok[1:-1])
        else:
            cleaned.append(tok)
    return cleaned


class LocalBotProcess:
    """Managed local bot subprocess with non-blocking I/O and Windows-safe cleanup."""

    def __init__(self, command: list[str], expect_debug: bool = False) -> None:
        self.command = command
        self.expect_debug = expect_debug
        self._stdout_q: queue.Queue[Optional[tuple[float, str]]] = queue.Queue()
        self._metrics_q: queue.Queue[dict[str, Any]] = queue.Queue()
        self._recent_stderr: deque[str] = deque(maxlen=20)
        self._stderr_lock = threading.Lock()
        self._closed = False

        self.proc = subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
        )

        self._stdout_thread = threading.Thread(
            target=self._read_stdout_loop,
            name=f"bridge-stdout-{self.proc.pid}",
            daemon=True,
        )
        self._stderr_thread = threading.Thread(
            target=self._read_stderr_loop,
            name=f"bridge-stderr-{self.proc.pid}",
            daemon=True,
        )
        self._stdout_thread.start()
        self._stderr_thread.start()

    def _read_stdout_loop(self) -> None:
        assert self.proc.stdout is not None
        try:
            for line in self.proc.stdout:
                self._stdout_q.put((time.perf_counter(), line))
        except Exception:
            pass
        finally:
            self._stdout_q.put(None)

    def _read_stderr_loop(self) -> None:
        assert self.proc.stderr is not None
        try:
            for line in self.proc.stderr:
                stripped = line.strip()
                if not stripped:
                    continue
                with self._stderr_lock:
                    self._recent_stderr.append(stripped)
                if stripped.startswith("{") and stripped.endswith("}"):
                    try:
                        parsed = json.loads(stripped)
                        if isinstance(parsed, dict):
                            self._metrics_q.put(parsed)
                    except json.JSONDecodeError:
                        pass
        except Exception:
            pass

    def send_line(self, line: str) -> bool:
        """Write a single line to stdin and flush immediately."""
        if self._closed or self.proc.stdin is None:
            return False
        if self.proc.poll() is not None:
            return False
        try:
            self.proc.stdin.write(line + "\n")
            self.proc.stdin.flush()
            return True
        except (BrokenPipeError, OSError, ValueError):
            return False

    def read_move(self, time_limit_ms: int) -> dict[str, Any]:
        """Wait for the bot's next move and measure pure local elapsed time in ms."""
        t_start = time.perf_counter()
        # Allow small local slack (+300ms) so slightly late moves still report exact bot_time_ms
        # for the server referee to adjudicate cleanly; kill if hung beyond slack.
        wait_limit_ms = (time_limit_ms + 300) if time_limit_ms > 0 else 0
        deadline = None if wait_limit_ms <= 0 else (t_start + wait_limit_ms / 1000.0)

        while True:
            if deadline is not None:
                remaining = deadline - time.perf_counter()
                if remaining <= 0:
                    return {
                        "ok": False,
                        "error": "TIMEOUT",
                        "detail": f"Local bot exceeded {time_limit_ms}ms limit",
                        "bot_time_ms": round((time.perf_counter() - t_start) * 1000.0, 2),
                    }
            else:
                remaining = None

            try:
                item = self._stdout_q.get(timeout=remaining)
            except queue.Empty:
                return {
                    "ok": False,
                    "error": "TIMEOUT",
                    "detail": f"Local bot exceeded {time_limit_ms}ms limit",
                    "bot_time_ms": round((time.perf_counter() - t_start) * 1000.0, 2),
                }

            if item is None:
                elapsed_ms = (time.perf_counter() - t_start) * 1000.0
                rc = self.proc.poll()
                tail = self.recent_stderr_summary()
                detail = f"EOF before move (exit={rc})"
                if tail:
                    detail += f"; stderr: {tail}"
                return {
                    "ok": False,
                    "error": "CRASH",
                    "detail": detail,
                    "bot_time_ms": round(elapsed_ms, 2),
                }

            t_recv, line = item
            elapsed_ms = (t_recv - t_start) * 1000.0
            stripped = line.strip()
            if not stripped:
                continue

            parsed = parse_bot_move(stripped)
            if parsed is None:
                return {
                    "ok": False,
                    "error": "INVALID_MOVE",
                    "detail": f"Invalid bot output format: {stripped!r}",
                    "bot_time_ms": round(elapsed_ms, 2),
                }

            r, c = parsed
            metrics = self.pop_turn_metrics((r, c))
            return {
                "ok": True,
                "row": r,
                "col": c,
                "bot_time_ms": round(elapsed_ms, 2),
                "metrics": metrics,
            }

    def pop_turn_metrics(
        self,
        move: tuple[int, int],
        wait_ms: int = 25,
    ) -> Optional[dict[str, Any]]:
        """Drain stderr JSON metrics and return the one matching this move."""
        drained: list[dict[str, Any]] = []
        while True:
            try:
                drained.append(self._metrics_q.get_nowait())
            except queue.Empty:
                break

        if not drained and self.expect_debug and wait_ms > 0:
            deadline = time.perf_counter() + wait_ms / 1000.0
            while time.perf_counter() < deadline:
                remaining = max(0.001, deadline - time.perf_counter())
                try:
                    drained.append(self._metrics_q.get(timeout=min(0.005, remaining)))
                    while True:
                        try:
                            drained.append(self._metrics_q.get_nowait())
                        except queue.Empty:
                            break
                    break
                except queue.Empty:
                    pass

        if not drained:
            return None

        target = [move[0], move[1]]
        for item in reversed(drained):
            if item.get("move") == target:
                return item
        return drained[-1]

    def recent_stderr_summary(self, max_lines: int = 3) -> str:
        with self._stderr_lock:
            lines = list(self._recent_stderr)[-max_lines:]
        return " | ".join(lines)

    def close(self) -> None:
        """Reliably terminate and reap the subprocess (Windows-safe)."""
        if self._closed:
            return
        self._closed = True

        if self.proc.stdin is not None:
            try:
                self.proc.stdin.close()
            except OSError:
                pass

        if self.proc.poll() is None:
            try:
                self.proc.terminate()
            except OSError:
                pass
            try:
                self.proc.wait(timeout=0.5)
            except subprocess.TimeoutExpired:
                pass

        if self.proc.poll() is None:
            try:
                self.proc.kill()
            except OSError:
                pass
            try:
                self.proc.wait(timeout=0.5)
            except subprocess.TimeoutExpired:
                pass

        if self.proc.poll() is None and os.name == "nt":
            try:
                subprocess.run(
                    ["taskkill", "/F", "/T", "/PID", str(self.proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    timeout=3.0,
                    check=False,
                )
            except (OSError, subprocess.SubprocessError):
                pass
            try:
                self.proc.wait(timeout=0.5)
            except subprocess.TimeoutExpired:
                pass

        for pipe in (self.proc.stdout, self.proc.stderr):
            if pipe is not None:
                try:
                    pipe.close()
                except OSError:
                    pass

        self._stdout_thread.join(timeout=0.5)
        self._stderr_thread.join(timeout=0.5)


class BridgeError(Exception):
    """Fatal bridge protocol error (e.g. invalid room or auth)."""


class HttpJsonClient:
    """Minimal stdlib HTTP+JSON client."""

    def __init__(self, base_url: str) -> None:
        self.base_url = base_url.rstrip("/")

    def request_json(
        self,
        method: str,
        path: str,
        payload: Optional[dict[str, Any]] = None,
        timeout: float = 15.0,
    ) -> tuple[int, dict[str, Any]]:
        url = self.base_url + path
        data: Optional[bytes] = None
        headers = {"Accept": "application/json"}
        if payload is not None:
            data = json.dumps(payload, ensure_ascii=False).encode("utf-8")
            headers["Content-Type"] = "application/json; charset=utf-8"

        req = urllib.request.Request(url=url, data=data, headers=headers, method=method)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                raw = resp.read().decode("utf-8", errors="replace")
                parsed = json.loads(raw) if raw.strip() else {}
                return resp.status, parsed if isinstance(parsed, dict) else {"data": parsed}
        except urllib.error.HTTPError as exc:
            raw = ""
            try:
                raw = exc.read().decode("utf-8", errors="replace")
            except Exception:
                pass
            try:
                body = json.loads(raw) if raw.strip() else {}
            except json.JSONDecodeError:
                body = {"error": raw or str(exc)}
            return exc.code, body if isinstance(body, dict) else {"error": str(body)}


class RemoteBridge:
    """Coordinates HTTP Long Polling with a local Omok bot subprocess."""

    def __init__(
        self,
        server_url: str,
        room_code: str,
        bot_executable: str,
        bot_args: list[str],
        bot_name: str,
        preferred_slot: Optional[str] = None,
        use_opening_flag: bool = True,
        poll_timeout_s: float = 25.0,
        quiet: bool = False,
    ) -> None:
        self.client = HttpJsonClient(server_url)
        self.room_code = room_code.strip().upper()
        self.bot_executable = bot_executable
        self.bot_args = bot_args
        self.bot_name = bot_name or Path(bot_executable).stem or "RemoteBot"
        self.preferred_slot = preferred_slot
        self.use_opening_flag = use_opening_flag
        self.poll_timeout_s = poll_timeout_s
        self.quiet = quiet

        self.slot: str = ""
        self.token: str = ""
        self._stop_event = threading.Event()
        self._proc: Optional[LocalBotProcess] = None
        self._role_code: str = "0"
        self._role_sent: bool = False
        self._turn_cache: dict[str, dict[str, Any]] = {}
        self._current_game_index: int = 0

    def log(self, msg: str) -> None:
        if not self.quiet:
            print(f"[bridge] {msg}", flush=True)

    def request_stop(self) -> None:
        """Signal-safe stop request: only sets the stop event without blocking."""
        self._stop_event.set()

    def stop(self) -> None:
        self._stop_event.set()
        self._close_bot()

    def _close_bot(self) -> None:
        if self._proc is not None:
            self._proc.close()
            self._proc = None
        self._role_sent = False

    def _join_room(self) -> None:
        payload: dict[str, Any] = {"name": self.bot_name}
        if self.preferred_slot:
            payload["slot"] = self.preferred_slot.upper()

        backoff = 0.5
        while not self._stop_event.is_set():
            try:
                status, body = self.client.request_json(
                    "POST",
                    f"/api/rooms/{urllib.parse.quote(self.room_code)}/join",
                    payload=payload,
                    timeout=10.0,
                )
            except (urllib.error.URLError, TimeoutError, OSError) as exc:
                self.log(f"Connection error joining room {self.room_code}: {exc} (retry in {backoff:.1f}s)")
                self._stop_event.wait(backoff)
                backoff = min(backoff * 2.0, 5.0)
                continue

            if 200 <= status < 300:
                self.slot = str(body["slot"])
                self.token = str(body["token"])
                self.log(
                    f"Joined room {self.room_code} as Slot {self.slot} ({self.bot_name}). Waiting for match..."
                )
                return

            err = body.get("error", f"HTTP {status}")
            if 400 <= status < 500:
                raise BridgeError(f"Failed to join room {self.room_code}: {err}")

            self.log(f"Server error {status} joining room: {err} (retry in {backoff:.1f}s)")
            self._stop_event.wait(backoff)
            backoff = min(backoff * 2.0, 5.0)

    def _build_bot_command(self, opening_arg: str) -> list[str]:
        cmd = [self.bot_executable, *self.bot_args]
        if opening_arg and self.use_opening_flag and "--opening" not in self.bot_args:
            cmd.extend(["--opening", opening_arg])
        return cmd

    def _handle_new_game(self, event: dict[str, Any]) -> None:
        self._close_bot()
        self._turn_cache.clear()
        self._current_game_index = int(event.get("game_index", 0))
        my_color = str(event.get("my_color", "BLACK")).upper()
        first_to_act = bool(event.get("first_to_act", my_color == "BLACK"))
        opening_arg = str(event.get("opening_arg") or "")
        opening_name = event.get("opening_name")

        self._role_code = "0" if my_color == "BLACK" else "1"
        self._role_sent = False

        cmd = self._build_bot_command(opening_arg)
        expect_debug = "--debug" in cmd
        op_str = f" opening={opening_name}" if opening_name else ""
        self.log(f"Game #{self._current_game_index} started: color={my_color}{op_str}")

        try:
            self._proc = LocalBotProcess(cmd, expect_debug=expect_debug)
        except OSError as exc:
            self.log(f"Failed to launch bot {cmd}: {exc}")
            self._proc = None
            return

        # If opponent moves first, send our role now so the bot initializes and blocks on stdin.
        # If we move first, defer sending role until `your_turn` arrives for exact turn timing.
        if not first_to_act:
            if self._proc.send_line(self._role_code):
                self._role_sent = True

    def _compute_turn_payload(self, event: dict[str, Any]) -> dict[str, Any]:
        turn_id = str(event["turn_id"])
        if turn_id in self._turn_cache:
            return self._turn_cache[turn_id]

        time_limit_ms = int(event.get("time_limit_ms", 2000))
        opponent_move = event.get("opponent_move")

        if self._proc is None:
            payload: dict[str, Any] = {
                "token": self.token,
                "turn_id": turn_id,
                "error": "CRASH",
                "detail": "Bot subprocess is not running",
                "bot_time_ms": 0.0,
            }
            self._turn_cache[turn_id] = payload
            return payload

        # Send role line (if deferred) or opponent move, then immediately time read_move()
        if opponent_move is None:
            if not self._role_sent:
                if not self._proc.send_line(self._role_code):
                    payload = {
                        "token": self.token,
                        "turn_id": turn_id,
                        "error": "CRASH",
                        "detail": f"Failed to write role '{self._role_code}' to bot stdin",
                        "bot_time_ms": 0.0,
                    }
                    self._turn_cache[turn_id] = payload
                    return payload
                self._role_sent = True
        else:
            if not self._role_sent:
                if not self._proc.send_line(self._role_code):
                    payload = {
                        "token": self.token,
                        "turn_id": turn_id,
                        "error": "CRASH",
                        "detail": f"Failed to write role '{self._role_code}' to bot stdin",
                        "bot_time_ms": 0.0,
                    }
                    self._turn_cache[turn_id] = payload
                    return payload
                self._role_sent = True
            opp_r, opp_c = int(opponent_move[0]), int(opponent_move[1])
            if not self._proc.send_line(f"PLAYER, {opp_r}, {opp_c}"):
                payload = {
                    "token": self.token,
                    "turn_id": turn_id,
                    "error": "CRASH",
                    "detail": f"Failed to send opponent move ({opp_r}, {opp_c})",
                    "bot_time_ms": 0.0,
                }
                self._turn_cache[turn_id] = payload
                return payload

        result = self._proc.read_move(time_limit_ms)
        if result["ok"]:
            payload = {
                "token": self.token,
                "turn_id": turn_id,
                "row": result["row"],
                "col": result["col"],
                "bot_time_ms": result["bot_time_ms"],
                "metrics": result.get("metrics"),
            }
        else:
            payload = {
                "token": self.token,
                "turn_id": turn_id,
                "error": result["error"],
                "detail": result.get("detail", ""),
                "bot_time_ms": result.get("bot_time_ms", 0.0),
            }
            self._close_bot()

        self._turn_cache[turn_id] = payload
        return payload

    def _submit_move_with_retry(self, payload: dict[str, Any]) -> None:
        path = f"/api/rooms/{urllib.parse.quote(self.room_code)}/move"
        backoff = 0.25
        for attempt in range(1, 9):
            if self._stop_event.is_set():
                return
            try:
                status, body = self.client.request_json(
                    "POST", path, payload=payload, timeout=15.0
                )
            except (urllib.error.URLError, TimeoutError, OSError) as exc:
                self.log(
                    f"Network error submitting turn {payload['turn_id']} "
                    f"(attempt {attempt}): {exc}; retrying in {backoff:.2f}s"
                )
                self._stop_event.wait(backoff)
                backoff = min(backoff * 2.0, 4.0)
                continue

            if 200 <= status < 300:
                if "row" in payload and "col" in payload:
                    self.log(
                        f"Game #{self._current_game_index} played ({payload['row']}, {payload['col']}) "
                        f"in {payload['bot_time_ms']:.1f}ms"
                    )
                else:
                    self.log(
                        f"Game #{self._current_game_index} reported {payload.get('error')} "
                        f"({payload.get('detail', '')})"
                    )
                return

            if status in (401, 404, 409, 410):
                self.log(f"Move rejected ({status}): {body.get('error', body)}")
                return

            self.log(f"Server error {status} on /move (attempt {attempt}), retrying...")
            self._stop_event.wait(backoff)
            backoff = min(backoff * 2.0, 4.0)

    def run(self) -> int:
        try:
            self._join_room()
            after_seq = 0
            backoff = 0.5

            while not self._stop_event.is_set():
                qs = urllib.parse.urlencode(
                    {
                        "slot": self.slot,
                        "token": self.token,
                        "after_seq": str(after_seq),
                    }
                )
                path = f"/api/rooms/{urllib.parse.quote(self.room_code)}/poll?{qs}"

                try:
                    status, event = self.client.request_json(
                        "GET", path, payload=None, timeout=self.poll_timeout_s
                    )
                except (urllib.error.URLError, TimeoutError, OSError) as exc:
                    if self._stop_event.is_set():
                        break
                    self.log(f"Poll error: {exc} (retry in {backoff:.1f}s)")
                    self._stop_event.wait(backoff)
                    backoff = min(backoff * 2.0, 5.0)
                    continue

                if status in (401, 404, 410):
                    self.log(f"Session ended by server ({status}): {event.get('error', '')}")
                    return 0
                if status >= 500:
                    self.log(f"Server error {status} during poll (retry in {backoff:.1f}s)")
                    self._stop_event.wait(backoff)
                    backoff = min(backoff * 2.0, 5.0)
                    continue
                if status >= 400:
                    self.log(f"Client error {status} during poll: {event}")
                    return 1

                backoff = 0.5
                ev_type = str(event.get("type", "wait"))
                ev_seq = int(event.get("seq", after_seq))

                if ev_type == "wait":
                    continue

                if ev_type == "new_game":
                    self._handle_new_game(event)
                    after_seq = max(after_seq, ev_seq)
                elif ev_type == "your_turn":
                    payload = self._compute_turn_payload(event)
                    self._submit_move_with_retry(payload)
                    after_seq = max(after_seq, ev_seq)
                elif ev_type == "game_over":
                    self._close_bot()
                    winner = event.get("winner_name") or "DRAW"
                    reason = event.get("reason", "")
                    self.log(
                        f"Game #{event.get('game_index', self._current_game_index)} over: "
                        f"{winner} [{reason}]"
                    )
                    after_seq = max(after_seq, ev_seq)
                elif ev_type == "match_over":
                    self._close_bot()
                    self.log("Match finished. Exiting cleanly.")
                    return 0
                else:
                    after_seq = max(after_seq, ev_seq)

            return 0
        except BridgeError as exc:
            self.log(f"ERROR: {exc}")
            return 1
        except KeyboardInterrupt:
            self.log("Interrupted by user. Shutting down...")
            return 0
        finally:
            self._close_bot()


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="0-install HTTP Long-Polling bridge for remote Omok bot matches."
    )
    parser.add_argument(
        "--server",
        required=True,
        help="Match server base URL (e.g. http://localhost:8000)",
    )
    parser.add_argument(
        "--room",
        required=True,
        help="4-character room code (e.g. A3K9)",
    )
    parser.add_argument(
        "--bot",
        required=True,
        help="Path to local bot executable (e.g. ./omok_bot.exe)",
    )
    parser.add_argument(
        "--args",
        default="",
        help="Optional extra CLI arguments passed to the bot (e.g. '--debug --strategy vcf')",
    )
    parser.add_argument(
        "--name",
        default="",
        help="Display name shown in the lobby and scoreboard",
    )
    parser.add_argument(
        "--slot",
        choices=("A", "B", "a", "b"),
        default=None,
        help="Optional preferred slot (A or B)",
    )
    parser.add_argument(
        "--opening-flag",
        action=argparse.BooleanOptionalAction,
        default=True,
        help="Pass --opening <moves> when server starts a suite opening (default: enabled)",
    )
    parser.add_argument(
        "--poll-timeout",
        type=float,
        default=25.0,
        help="Client HTTP timeout for long-polling requests in seconds (default: 25.0)",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress bridge status logs",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    parser = build_arg_parser()
    ns = parser.parse_args(argv)

    bridge = RemoteBridge(
        server_url=ns.server,
        room_code=ns.room,
        bot_executable=ns.bot,
        bot_args=split_cli_args(ns.args),
        bot_name=ns.name,
        preferred_slot=ns.slot,
        use_opening_flag=ns.opening_flag,
        poll_timeout_s=ns.poll_timeout,
        quiet=ns.quiet,
    )

    def _handle_sig(_signum: int, _frame: Any) -> None:
        bridge.request_stop()

    signal.signal(signal.SIGINT, _handle_sig)
    if hasattr(signal, "SIGTERM"):
        signal.signal(signal.SIGTERM, _handle_sig)

    return bridge.run()


if __name__ == "__main__":
    raise SystemExit(main())
