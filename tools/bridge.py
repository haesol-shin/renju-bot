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
from typing import Any, Callable, Optional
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

        popen_kwargs: dict[str, Any] = {}
        if os.name == "nt":
            popen_kwargs["creationflags"] = getattr(subprocess, "CREATE_NO_WINDOW", 0)

        self.proc = subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
            **popen_kwargs,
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
            elapsed_ms = max(0.0, (t_recv - t_start) * 1000.0)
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
                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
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


STATUS_LABELS: dict[str, str] = {
    "idle": "미연결",
    "connecting": "연결 중",
    "waiting": "대기",
    "playing": "대국 중",
    "stopped": "종료",
    "error": "오류",
}


def _format_ko_error(status: Optional[int], err: str, room_code: str) -> str:
    """Format a bridge HTTP or network error as a clear Korean message."""
    low = (err or "").lower()
    if status == 404 or "not found" in low:
        return f"방 '{room_code}'을(를) 찾을 수 없습니다."
    if status == 409 or "occupied" in low or "full" in low:
        return "방이 가득 찼거나 선택한 슬롯이 이미 사용 중입니다."
    if status == 400 and "remote_bot_vs_bot" in low:
        return "해당 방은 원격 대전 방이 아닙니다."
    if status == 401:
        return "인증 토큰이 유효하지 않습니다."
    if status is None:
        return f"원격 서버에 연결할 수 없습니다: {err}"
    return f"방 {room_code} 연결 오류 (HTTP {status}): {err}"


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
        exit_after_match: bool = False,
        poll_hold_s: Optional[float] = None,
        max_join_retries: Optional[int] = None,
        on_status: Optional[Callable[[dict[str, Any]], None]] = None,
    ) -> None:
        self.client = HttpJsonClient(server_url)
        self.room_code = room_code.strip().upper()
        self.bot_executable = bot_executable
        self.bot_args = bot_args
        self.bot_name = bot_name or Path(bot_executable).stem or "RemoteBot"
        self.preferred_slot = preferred_slot
        self.use_opening_flag = use_opening_flag
        self.poll_timeout_s = poll_timeout_s
        self.poll_hold_s = poll_hold_s
        self.max_join_retries = max_join_retries
        self.on_status = on_status
        self.quiet = quiet

        self.slot: str = ""
        self.token: str = ""
        self.last_error: str = ""
        self.exit_after_match = exit_after_match
        self._stop_event = threading.Event()
        self._state_lock = threading.Lock()
        self._status: str = "idle"
        self._message: str = "원격 방에 연결되어 있지 않습니다."
        self._my_color: str = ""
        self._moves_played: int = 0
        self._left_room: bool = False
        self._proc: Optional[LocalBotProcess] = None
        self._role_code: str = "0"
        self._role_sent: bool = False
        self._turn_cache: dict[str, dict[str, Any]] = {}
        self._current_game_index: int = 0

    def _set_status(self, status: str, message: str, *, error: Optional[str] = None) -> None:
        with self._state_lock:
            self._status = status
            self._message = message
            if error is not None:
                self.last_error = error
            snap = self._build_snapshot_locked()
        if self.on_status is not None:
            try:
                self.on_status(snap)
            except Exception:
                pass

    def _build_snapshot_locked(self) -> dict[str, Any]:
        return {
            "status": self._status,
            "status_label": STATUS_LABELS.get(self._status, self._status),
            "message": self._message,
            "server_url": self.client.base_url,
            "room_code": self.room_code,
            "slot": self.slot,
            "bot_name": self.bot_name,
            "game_index": self._current_game_index,
            "my_color": self._my_color,
            "moves_played": self._moves_played,
            "last_error": self.last_error,
        }

    def status_snapshot(self) -> dict[str, Any]:
        """Thread-safe snapshot of current bridge state."""
        with self._state_lock:
            return self._build_snapshot_locked()

    def log(self, msg: str) -> None:
        if not self.quiet:
            print(f"[bridge] {msg}", flush=True)

    def request_stop(self) -> None:
        """Signal-safe stop request: only sets the stop event without blocking."""
        self._stop_event.set()

    def stop(self) -> None:
        self._stop_event.set()
        self._close_bot()
        self._leave_room()

    def _close_bot(self) -> None:
        if self._proc is not None:
            self._proc.close()
            self._proc = None
        self._role_sent = False

    def _join_room(self) -> None:
        self._set_status("connecting", f"방 {self.room_code}에 연결 중...")
        payload: dict[str, Any] = {"name": self.bot_name}
        if self.preferred_slot:
            payload["slot"] = self.preferred_slot.upper()

        backoff = 0.5
        attempts = 0
        while not self._stop_event.is_set():
            attempts += 1
            try:
                status, body = self.client.request_json(
                    "POST",
                    f"/api/rooms/{urllib.parse.quote(self.room_code)}/join",
                    payload=payload,
                    timeout=10.0,
                )
            except (urllib.error.URLError, TimeoutError, OSError) as exc:
                ko_err = _format_ko_error(None, str(exc), self.room_code)
                if self.max_join_retries is not None and attempts >= self.max_join_retries:
                    raise BridgeError(ko_err) from exc
                self._set_status("connecting", f"{ko_err} ({backoff:.1f}초 후 재시도)")
                self.log(f"Connection error joining room {self.room_code}: {exc} (retry in {backoff:.1f}s)")
                self._stop_event.wait(backoff)
                backoff = min(backoff * 2.0, 5.0)
                continue

            if 200 <= status < 300:
                with self._state_lock:
                    self.slot = str(body["slot"])
                    self.token = str(body["token"])
                    self._left_room = False
                self._set_status(
                    "waiting",
                    f"방 {self.room_code} (Slot {self.slot}) 연결 완료 — 대국 시작 대기 중",
                    error="",
                )
                self.log(
                    f"[연결 완료] 방 {self.room_code} - Slot {self.slot} ({self.bot_name}) 입장!\n"
                    f"  ▶ 브라우저 관전 화면으로 돌아가세요. 방장이 [원격 대전 시작]을 누르면 자동 진행됩니다.\n"
                    f"  ▶ 대국이 끝날 때까지 이 창을 닫지 마세요."
                )
                return

            err = str(body.get("error", f"HTTP {status}"))
            if 400 <= status < 500:
                raise BridgeError(_format_ko_error(status, err, self.room_code))

            ko_err = _format_ko_error(status, err, self.room_code)
            if self.max_join_retries is not None and attempts >= self.max_join_retries:
                raise BridgeError(ko_err)
            self._set_status("connecting", f"{ko_err} ({backoff:.1f}초 후 재시도)")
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
        with self._state_lock:
            self._my_color = my_color

        cmd = self._build_bot_command(opening_arg)
        expect_debug = "--debug" in cmd
        op_str = f" opening={opening_name}" if opening_name else ""
        self.log(f"Game #{self._current_game_index} started: color={my_color}{op_str}")

        try:
            self._proc = LocalBotProcess(cmd, expect_debug=expect_debug)
        except OSError as exc:
            err_msg = f"봇 실행 실패: {exc}"
            self._set_status("error", err_msg, error=err_msg)
            self.log(f"Failed to launch bot {cmd}: {exc}")
            self._proc = None
            return

        color_ko = "흑" if my_color == "BLACK" else "백"
        self._set_status("playing", f"대국 중 (Game #{self._current_game_index}, {color_ko})")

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
                    with self._state_lock:
                        self._moves_played += 1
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
            if self._stop_event.is_set():
                self._set_status("stopped", "원격 참가를 중지했습니다.")
                return 0
            after_seq = 0
            backoff = 0.5

            while not self._stop_event.is_set():
                params = {
                    "slot": self.slot,
                    "token": self.token,
                    "after_seq": str(after_seq),
                }
                if self.poll_hold_s is not None:
                    params["timeout"] = f"{self.poll_hold_s:.2f}"
                qs = urllib.parse.urlencode(params)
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
                    if self._stop_event.is_set():
                        self._set_status("stopped", "원격 참가를 중지했습니다.")
                    else:
                        self._set_status("stopped", "서버에서 연결이 종료되었습니다.")
                    self.log(f"Session ended by server ({status}): {event.get('error', '')}")
                    return 0
                if status >= 500:
                    self.log(f"Server error {status} during poll (retry in {backoff:.1f}s)")
                    self._stop_event.wait(backoff)
                    backoff = min(backoff * 2.0, 5.0)
                    continue
                if status >= 400:
                    ko_err = _format_ko_error(status, str(event.get("error", event)), self.room_code)
                    self._set_status("error", ko_err, error=ko_err)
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
                    g_idx = event.get("game_index", self._current_game_index)
                    self._set_status("waiting", f"Game #{g_idx} 종료 ({winner}) — 다음 대국 대기 중")
                    self.log(
                        f"Game #{g_idx} over: "
                        f"{winner} [{reason}]"
                    )
                    after_seq = max(after_seq, ev_seq)
                elif ev_type == "match_over":
                    self._close_bot()
                    if self.exit_after_match:
                        self._set_status("stopped", "대국이 완료되어 연결을 종료했습니다.")
                        self.log("Match finished. Exiting cleanly.")
                        return 0
                    self._set_status(
                        "waiting",
                        f"방 {self.room_code} (Slot {self.slot}) 라운드 종료 — 다음 라운드 대기 중",
                    )
                    self.log(
                        "[라운드 종료] 연결을 유지한 채 다음 라운드를 기다립니다.\n"
                        "  ▶ 방장이 새 라운드를 시작하면 자동으로 이어집니다. 나가려면 Ctrl+C 또는 창 닫기."
                    )
                    after_seq = max(after_seq, ev_seq)
                else:
                    after_seq = max(after_seq, ev_seq)

            self._set_status("stopped", "원격 참가를 중지했습니다.")
            return 0
        except BridgeError as exc:
            self._set_status("error", str(exc), error=str(exc))
            self.log(f"[오류] {exc}")
            return 1
        except KeyboardInterrupt:
            self._set_status("stopped", "원격 참가를 중지했습니다.")
            self.log("Interrupted by user. Shutting down...")
            return 0
        finally:
            self._close_bot()
            self._leave_room()

    def _leave_room(self) -> None:
        """Best-effort: release our slot so the room can be re-joined immediately."""
        with self._state_lock:
            token = getattr(self, "token", "")
            if not token or self._left_room:
                return
            self._left_room = True
        try:
            self.client.request_json(
                "POST",
                f"/api/rooms/{urllib.parse.quote(self.room_code)}/leave",
                payload={"token": token},
                timeout=3.0,
            )
        except Exception:  # noqa: BLE001 - shutting down anyway
            pass


CONFIG_PATH = Path(__file__).with_name("bridge_config.json")
_ROOM_RE = re.compile(r"^[A-Za-z0-9]{4,6}$")
_FORM_FIELDS = ("server", "room", "bot", "name", "args")

_UI_HTML = """<!DOCTYPE html><html lang="ko"><head><meta charset="utf-8"><title>Omok Bridge</title>
<style>body{font-family:system-ui,'Malgun Gothic',sans-serif;max-width:520px;margin:30px auto;padding:0 12px}
label{display:block;margin-top:12px;font-weight:600}input{width:100%;padding:6px;box-sizing:border-box}
button{margin-top:16px;padding:8px 16px;cursor:pointer}#msg{margin-top:14px;white-space:pre-wrap;padding:10px;border-radius:6px;background:#f4f6f9;display:none}
.hint{color:#666;font-size:12px;font-weight:400}.warn{color:#b45309;font-weight:600}</style>
</head><body><h2>오목 봇 원격 대전 연결</h2>
<label>서버 주소<input id="server"></label>
<label>방 코드<input id="room" maxlength="6"></label>
<label>봇 실행 파일 경로 <span class="hint">(탐색기 Shift+우클릭 → 경로로 복사, 따옴표 자동 제거)</span><input id="bot" placeholder="C:\\path\\omok_bot.exe"></label>
<label>봇 이름<input id="name"></label>
<label>추가 인자 <span class="hint">(선택, 예: --debug)</span><input id="args"></label>
<button id="go">연결</button><div id="msg"></div>
<script>
const token = new URLSearchParams(location.search).get('t') || '';
const ids = ['server','room','bot','name','args'];
fetch('/defaults?t=' + encodeURIComponent(token)).then(r => r.json()).then(d => ids.forEach(k => { document.getElementById(k).value = d[k] || ''; }));
const msg = document.getElementById('msg');
const botEl = document.getElementById('bot');
const nameEl = document.getElementById('name');
botEl.addEventListener('input', () => {
  const cleaned = botEl.value.trim().replace(/^["']+|["']+$/g, '');
  if (!nameEl.value.trim() && cleaned) {
    const base = cleaned.split(/[\\\\/]/).pop().replace(/\\.exe$/i, '');
    if (base) nameEl.value = base;
  }
});
function showMsg(t) { msg.style.display = 'block'; msg.textContent = t; }
document.getElementById('go').onclick = async () => {
  const body = {}; ids.forEach(k => body[k] = document.getElementById(k).value.trim());
  showMsg('연결 중...');
  const r = await fetch('/connect', {method: 'POST', headers: {'Content-Type': 'application/json', 'X-Token': token}, body: JSON.stringify(body)});
  const d = await r.json();
  if (!r.ok) { showMsg('오류: ' + d.error); return; }
  showMsg('연결 요청 완료! 잠시만 기다려 주세요...\\n※ 검은 터미널 창은 대국이 끝날 때까지 닫지 마세요!');
  poll();
};
async function poll() {
  try {
    const d = await (await fetch('/status?t=' + encodeURIComponent(token))).json();
    if (!d.running) {
      showMsg(d.last_error ? ('연결 실패: ' + d.last_error) : ('브리지가 종료되었습니다 (코드 ' + d.exit_code + ').'));
      return;
    }
    if (d.slot) {
      showMsg('연결 완료! (Slot ' + d.slot + ')\\n▶ 브라우저의 초대(관전) 탭으로 돌아가세요.\\n※ 검은 터미널 창은 대국이 끝날 때까지 닫지 마세요!');
    }
    setTimeout(poll, 1200);
  } catch (_) {}
}
</script></body></html>"""


def discover_repo_bot() -> str:
    """Best-effort: find a built omok_bot next to this repo (only when run from the repo)."""
    root = Path(__file__).resolve().parent.parent
    for rel in ("build/release/omok_bot.exe", "build/Release/omok_bot.exe", "build/debug/omok_bot.exe", "omok_bot.exe"):
        cand = root / rel
        if cand.is_file():
            return str(cand)
    return ""


def load_saved_config() -> dict[str, str]:
    try:
        raw = json.loads(CONFIG_PATH.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    if not isinstance(raw, dict):
        return {}
    return {k: str(raw[k]) for k in _FORM_FIELDS if isinstance(raw.get(k), str)}


def save_config(values: dict[str, str]) -> None:
    try:
        CONFIG_PATH.write_text(json.dumps({k: values.get(k, "") for k in _FORM_FIELDS}, ensure_ascii=False, indent=2), encoding="utf-8")
    except OSError:
        pass  # best effort


def validate_form(values: Any) -> tuple[Optional[dict[str, str]], str]:
    """Validate the UI form payload. Returns (clean_values, error)."""
    if not isinstance(values, dict):
        return None, "Invalid form."
    clean = {k: str(values.get(k) or "").strip() for k in _FORM_FIELDS}
    clean["bot"] = clean["bot"].strip("\"'").strip()
    parsed = urllib.parse.urlsplit(clean["server"])
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        return None, "서버 주소는 http:// 또는 https:// 로 시작해야 합니다."
    if not _ROOM_RE.match(clean["room"]):
        return None, "방 코드는 영문/숫자 4~6자입니다."
    if not clean["bot"] or not Path(clean["bot"]).is_file():
        return None, "봇 실행 파일을 찾을 수 없습니다."
    clean["name"] = clean["name"][:64]
    return clean, ""


def run_ui(defaults: dict[str, str], port: int = 0, open_browser: bool = True) -> int:
    """Serve a loopback-only form, then run the bridge once the user submits it."""
    import secrets
    import webbrowser
    from http.server import BaseHTTPRequestHandler, HTTPServer

    token = secrets.token_urlsafe(16)
    state: dict[str, Any] = {"bridge": None, "thread": None, "exit_code": None}
    form_defaults = {**{k: "" for k in _FORM_FIELDS}, **load_saved_config(), **{k: v for k, v in defaults.items() if v}}
    if not form_defaults["bot"]:
        form_defaults["bot"] = discover_repo_bot()
    if not form_defaults["name"] and form_defaults["bot"]:
        form_defaults["name"] = Path(form_defaults["bot"]).stem

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_args: Any) -> None:
            pass

        def _host_ok(self) -> bool:
            # Reject DNS-rebinding: Host must be exactly our loopback address.
            host = (self.headers.get("Host") or "").split(":")[0]
            return host in ("127.0.0.1", "localhost")

        def _token_ok(self, supplied: str) -> bool:
            import hmac
            return hmac.compare_digest(supplied.encode("utf-8"), token.encode("utf-8"))

        def _send(self, status: int, payload: Any, ctype: str = "application/json; charset=utf-8") -> None:
            data = payload.encode("utf-8") if isinstance(payload, str) else json.dumps(payload, ensure_ascii=False).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self) -> None:
            if not self._host_ok():
                self._send(403, {"error": "bad host"})
                return
            parts = urllib.parse.urlsplit(self.path)
            supplied = (urllib.parse.parse_qs(parts.query).get("t") or [""])[0]
            if not self._token_ok(supplied):
                self._send(403, {"error": "bad token"})
                return
            if parts.path == "/":
                self._send(200, _UI_HTML, "text/html; charset=utf-8")
            elif parts.path == "/defaults":
                self._send(200, form_defaults)
            elif parts.path == "/status":
                thread = state["thread"]
                br = state["bridge"]
                self._send(200, {
                    "running": bool(thread and thread.is_alive()),
                    "exit_code": state["exit_code"],
                    "slot": br.slot if br is not None else "",
                    "last_error": br.last_error if br is not None else "",
                })
            else:
                self._send(404, {"error": "not found"})

        def do_POST(self) -> None:
            if not self._host_ok() or not self._token_ok(self.headers.get("X-Token") or ""):
                self._send(403, {"error": "forbidden"})
                return
            if urllib.parse.urlsplit(self.path).path != "/connect":
                self._send(404, {"error": "not found"})
                return
            if state["thread"] is not None and state["thread"].is_alive():
                self._send(409, {"error": "이미 연결되어 있습니다."})
                return
            try:
                length = int(self.headers.get("Content-Length") or "0")
                if not 0 < length <= 16384:
                    raise ValueError("bad length")
                values = json.loads(self.rfile.read(length).decode("utf-8"))
            except (ValueError, UnicodeDecodeError):
                self._send(400, {"error": "Invalid JSON."})
                return
            clean, err = validate_form(values)
            if clean is None:
                self._send(400, {"error": err})
                return
            save_config(clean)
            bridge = RemoteBridge(
                server_url=clean["server"],
                room_code=clean["room"],
                bot_executable=clean["bot"],
                bot_args=split_cli_args(clean["args"]),
                bot_name=clean["name"],
            )
            state["bridge"] = bridge

            def _run() -> None:
                state["exit_code"] = bridge.run()

            state["thread"] = threading.Thread(target=_run, name="bridge-run", daemon=True)
            state["thread"].start()
            self._send(200, {"ok": True})

    httpd = HTTPServer(("127.0.0.1", port), Handler)
    url = f"http://127.0.0.1:{httpd.server_address[1]}/?t={token}"
    print(f"Bridge form: {url}", flush=True)
    if open_browser:
        webbrowser.open(url)
    ui_thread = threading.Thread(target=httpd.serve_forever, kwargs={"poll_interval": 0.2}, daemon=True)
    ui_thread.start()
    try:
        while state["thread"] is None or state["thread"].is_alive():
            time.sleep(0.3)
        if state["exit_code"]:
            time.sleep(1.8)
    except KeyboardInterrupt:
        if state["bridge"] is not None:
            state["bridge"].request_stop()
    finally:
        httpd.shutdown()
        httpd.server_close()
    return int(state["exit_code"] or 0)


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="0-install HTTP Long-Polling bridge for remote Omok bot matches."
    )
    parser.add_argument(
        "--server",
        default="",
        help="Match server base URL (e.g. http://localhost:8000)",
    )
    parser.add_argument(
        "--room",
        default="",
        help="4-character room code (e.g. A3K9)",
    )
    parser.add_argument(
        "--bot",
        default="",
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
        "--exit-after-match",
        action="store_true",
        help="Exit when the match ends instead of staying connected for the next round (for scripts)",
    )
    parser.add_argument(
        "--ui",
        action="store_true",
        help="Open a local web form (127.0.0.1) to enter server/room/bot/name instead of CLI flags",
    )
    parser.add_argument(
        "--ui-port",
        type=int,
        default=0,
        help="Port for --ui form (default: random free port)",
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

    if ns.ui:
        return run_ui(
            {"server": ns.server, "room": ns.room, "bot": ns.bot, "name": ns.name, "args": ns.args},
            port=ns.ui_port,
        )
    if not (ns.server and ns.room and ns.bot):
        parser.error("--server, --room and --bot are required (or use --ui)")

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
        exit_after_match=ns.exit_after_match,
    )

    def _handle_sig(_signum: int, _frame: Any) -> None:
        bridge.request_stop()

    signal.signal(signal.SIGINT, _handle_sig)
    if hasattr(signal, "SIGTERM"):
        signal.signal(signal.SIGTERM, _handle_sig)

    return bridge.run()


if __name__ == "__main__":
    raise SystemExit(main())
