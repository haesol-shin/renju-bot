"""CLI Arena for automated 15x15 RIF Renju bot matches.

Pure Python 3.12 standard-library match runner supporting:
- Both `COMP, r, c` and `COM: r, c` bot output protocols (case-insensitive)
- Symmetric 3-move opening suites (`--opening-suite`) or empty-board matches (`--opening-mode none`)
- Strict wall-clock turn timeout checking (`--time-limit-ms`, default 2000ms) and slow-turn warnings (`--warn-ms`, default 1800ms)
- Asynchronous non-blocking stderr reader with `--debug` JSON telemetry capture
- Reliable Windows subprocess cleanup (`terminate` -> `kill` -> `taskkill /F /T /PID`)
- Full JSONL game logs with blunder detection (`--out`) and Markdown summary tables (`--markdown`)
"""

from __future__ import annotations

import argparse
from collections import deque
import concurrent.futures
from dataclasses import dataclass, field
import json
import math
import os
from pathlib import Path
import queue
import re
import shlex
import subprocess
import sys
import threading
import time
from typing import Any, Callable, Optional, Sequence
import urllib.request

try:
    from tools.renju_referee import (
        OPENING_SUITE_10,
        OPENING_SUITE_26,
        MoveOutcome,
        Opening,
        RenjuBoard,
        Stone,
        parse_opening_arg,
    )
except ImportError:
    from renju_referee import (  # type: ignore[no-redef]
        OPENING_SUITE_10,
        OPENING_SUITE_26,
        MoveOutcome,
        Opening,
        RenjuBoard,
        Stone,
        parse_opening_arg,
    )


# Canonical end reasons
REASON_FIVE_IN_A_ROW = "FIVE_IN_A_ROW"
REASON_FORBIDDEN_BLACK = "FORBIDDEN_BLACK"
REASON_TIMEOUT = "TIMEOUT"
REASON_INVALID_MOVE = "INVALID_MOVE"
REASON_CRASH = "CRASH"
REASON_DRAW = "DRAW"

ALL_END_REASONS: tuple[str, ...] = (
    REASON_FIVE_IN_A_ROW,
    REASON_FORBIDDEN_BLACK,
    REASON_TIMEOUT,
    REASON_INVALID_MOVE,
    REASON_CRASH,
    REASON_DRAW,
)

# Accepts "COMP, 7, 7", "COM: 7, 7", "COMP: 7, 7", "COM, 7, 7" (case-insensitive)
_MOVE_LINE_RE = re.compile(
    r"^\s*COMP?\s*[,:]\s*(-?\d+)\s*,\s*(-?\d+)\s*$",
    re.IGNORECASE,
)

DEFAULT_BLUNDER_THRESHOLD = 300.0
DEFAULT_OPENINGS_FILE: str = str(
    Path(__file__).resolve().parent / "openings" / "balanced.txt"
)
# The desktop launcher has no console, so each console child (bots, taskkill)
# would otherwise open its own window.
NO_WINDOW: int = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0


def load_openings_file(path: str | Path) -> list[Opening]:
    """Load openings from a text file (one opening per line, `#` comments ignored).

    Each non-empty, non-comment line may be either:
      - `r1,c1;r2,c2;...` (auto-named `OP-0001`, `OP-0002`, ...)
      - `<name> <r1,c1;r2,c2;...>` (explicit opening name + move list)
    """
    file_path = Path(path)
    if not file_path.is_file():
        raise FileNotFoundError(f"Openings file not found: {file_path}")

    openings: list[Opening] = []
    for line_no, raw in enumerate(
        file_path.read_text(encoding="utf-8").splitlines(), start=1
    ):
        text = raw.strip()
        if not text or text.startswith("#"):
            continue
        parts = text.split(None, 1)
        if len(parts) == 2:
            name, moves_str = parts[0], parts[1].strip()
        else:
            name = f"OP-{len(openings) + 1:04d}"
            moves_str = parts[0]
        moves = parse_opening_arg(moves_str)
        if not moves:
            raise ValueError(f"Empty opening at {file_path}:{line_no}")
        openings.append(Opening(name=name, moves=tuple(moves)))  # type: ignore[arg-type]

    if not openings:
        raise ValueError(f"Openings file contains no openings: {file_path}")
    return openings


def parse_bot_move(line: str) -> Optional[tuple[int, int]]:
    """Parse a bot move output line (`COMP, r, c` or `COM: r, c`)."""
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


@dataclass(frozen=True)
class BotConfig:
    executable: str
    args: tuple[str, ...] = ()
    name: str = ""
    protocol: str = "stdin"  # "stdin" (course protocol) or "pbrain" (Gomocup adapter)
    timeout_turn_ms: int = 1650  # INFO timeout_turn for pbrain engines

    @property
    def display_name(self) -> str:
        if self.name:
            return self.name
        stem = Path(self.executable).stem
        return stem or self.executable

    @property
    def expects_debug(self) -> bool:
        return "--debug" in self.args

    def build_command(self, opening_arg: Optional[str] = None) -> list[str]:
        cmd = [self.executable, *self.args]
        if opening_arg:
            cmd.extend(["--opening", opening_arg])
        return cmd

    def launch(self, opening_arg: Optional[str] = None) -> BotProcess:
        """Start the bot process using its protocol."""
        if self.protocol == "pbrain":
            try:
                from tools.pbrain import PbrainProcess, parse_opening_arg
            except ImportError:
                from pbrain import PbrainProcess, parse_opening_arg  # type: ignore[no-redef]
            return PbrainProcess(
                [self.executable, *self.args],
                opening_moves=parse_opening_arg(opening_arg),
                timeout_turn_ms=self.timeout_turn_ms,
            )
        return BotProcess(self.build_command(opening_arg), expect_debug=self.expects_debug)


@dataclass
class ReadMoveResult:
    status: str  # "OK", "TIMEOUT", "INVALID_MOVE", "CRASH"
    elapsed_ms: float
    move: Optional[tuple[int, int]] = None
    raw_line: str = ""
    detail: str = ""


class BotProcess:
    """Managed subprocess wrapper with non-blocking stdout/stderr readers and strict cleanup."""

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
            creationflags=NO_WINDOW,
        )

        self._stdout_thread = threading.Thread(
            target=self._read_stdout_loop,
            name=f"bot-stdout-{self.proc.pid}",
            daemon=True,
        )
        self._stderr_thread = threading.Thread(
            target=self._read_stderr_loop,
            name=f"bot-stderr-{self.proc.pid}",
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
        """Send a single line to the bot's stdin and flush immediately."""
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

    def read_move(self, time_limit_ms: int) -> ReadMoveResult:
        """Wait for the next move line from stdout within `time_limit_ms` (0 = unlimited)."""
        t_start = time.perf_counter()
        deadline = None if time_limit_ms <= 0 else (t_start + time_limit_ms / 1000.0)

        while True:
            if deadline is not None:
                remaining = deadline - time.perf_counter()
                if remaining <= 0:
                    return ReadMoveResult(
                        status=REASON_TIMEOUT,
                        elapsed_ms=(time.perf_counter() - t_start) * 1000.0,
                        detail=f"Exceeded {time_limit_ms}ms wall-clock limit",
                    )
            else:
                remaining = None

            try:
                item = self._stdout_q.get(timeout=remaining)
            except queue.Empty:
                return ReadMoveResult(
                    status=REASON_TIMEOUT,
                    elapsed_ms=(time.perf_counter() - t_start) * 1000.0,
                    detail=f"Exceeded {time_limit_ms}ms wall-clock limit",
                )

            if item is None:
                elapsed_ms = (time.perf_counter() - t_start) * 1000.0
                rc = self.proc.poll()
                tail = self.recent_stderr_summary()
                detail = f"EOF before move (exit={rc})"
                if tail:
                    detail += f"; stderr: {tail}"
                return ReadMoveResult(
                    status=REASON_CRASH,
                    elapsed_ms=elapsed_ms,
                    detail=detail,
                )

            t_recv, line = item
            elapsed_ms = (t_recv - t_start) * 1000.0
            if time_limit_ms > 0 and elapsed_ms > time_limit_ms:
                return ReadMoveResult(
                    status=REASON_TIMEOUT,
                    elapsed_ms=elapsed_ms,
                    raw_line=line.strip(),
                    detail=f"Move arrived at {elapsed_ms:.1f}ms > {time_limit_ms}ms limit",
                )

            stripped = line.strip()
            if not stripped:
                continue

            parsed = parse_bot_move(stripped)
            if parsed is None:
                return ReadMoveResult(
                    status=REASON_INVALID_MOVE,
                    elapsed_ms=elapsed_ms,
                    raw_line=stripped,
                    detail=f"Invalid output format: {stripped!r}",
                )

            return ReadMoveResult(
                status="OK",
                elapsed_ms=elapsed_ms,
                move=parsed,
                raw_line=stripped,
            )

    def pop_turn_metrics(
        self,
        move: tuple[int, int],
        wait_ms: int = 20,
    ) -> Optional[dict[str, Any]]:
        """Collect latest JSON telemetry from stderr for the just-played move."""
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
                    # Drain any burst that arrived together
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

        # Prefer the latest metric matching this move if present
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
        """Reliably terminate and reap the subprocess (Windows-safe, zero zombies)."""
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
                    creationflags=NO_WINDOW,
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

    def __enter__(self) -> BotProcess:
        return self

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.close()


@dataclass
class TurnRecord:
    turn: int
    color: str  # "BLACK" or "WHITE"
    side: str  # "A" or "B" (or "OPENING" for pre-applied opening moves)
    row: int
    col: int
    is_opening: bool = False
    time_ms: float = 0.0
    metrics: Optional[dict[str, Any]] = None

    def to_dict(self) -> dict[str, Any]:
        return {
            "turn": self.turn,
            "color": self.color,
            "side": self.side,
            "row": self.row,
            "col": self.col,
            "is_opening": self.is_opening,
            "time_ms": round(self.time_ms, 2),
            "metrics": self.metrics,
        }


@dataclass
class GameRecord:
    game_index: int
    black_side: str  # "A" or "B"
    white_side: str  # "B" or "A"
    black_name: str
    white_name: str
    opening_name: Optional[str] = None
    opening_moves: list[list[int]] = field(default_factory=list)
    winner: Optional[str] = None  # "A", "B", or None (draw)
    winner_color: Optional[str] = None  # "BLACK", "WHITE", or None
    winner_name: Optional[str] = None
    reason: str = REASON_DRAW
    detail: str = ""
    moves: list[TurnRecord] = field(default_factory=list)
    blunder_turns: list[dict[str, Any]] = field(default_factory=list)

    def to_dict(self) -> dict[str, Any]:
        return {
            "game_index": self.game_index,
            "opening_name": self.opening_name,
            "opening_moves": self.opening_moves,
            "black": self.black_name,
            "white": self.white_name,
            "black_side": self.black_side,
            "white_side": self.white_side,
            "winner": self.winner,
            "winner_color": self.winner_color,
            "winner_name": self.winner_name,
            "reason": self.reason,
            "detail": self.detail,
            "total_moves": len(self.moves),
            "blunder_turns": self.blunder_turns,
            "moves": [m.to_dict() for m in self.moves],
        }


def detect_blunders(
    moves: list[TurnRecord],
    threshold: float = DEFAULT_BLUNDER_THRESHOLD,
) -> list[dict[str, Any]]:
    """Detect sharp evaluation drops from `--debug` score telemetry."""
    blunders: list[dict[str, Any]] = []
    last_score: dict[str, float] = {}
    for rec in moves:
        if rec.is_opening or not isinstance(rec.metrics, dict):
            continue
        raw_score = rec.metrics.get("score")
        if not isinstance(raw_score, (int, float)) or isinstance(raw_score, bool):
            continue
        score = float(raw_score)
        prev = last_score.get(rec.color)
        if prev is not None and (score - prev) <= -threshold:
            blunders.append(
                {
                    "turn": rec.turn,
                    "color": rec.color,
                    "side": rec.side,
                    "prev_score": prev,
                    "new_score": score,
                    "delta": round(score - prev, 2),
                }
            )
        last_score[rec.color] = score
    return blunders


def play_game(
    game_index: int,
    bot_a: BotConfig,
    bot_b: BotConfig,
    a_is_black: bool,
    time_limit_ms: int = 2000,
    opening: Optional[Opening] = None,
    on_event: Optional[Callable[[dict[str, Any]], None]] = None,
) -> GameRecord:
    """Run a single Renju game between Bot A and Bot B with full referee enforcement."""
    black_cfg, black_side = (bot_a, "A") if a_is_black else (bot_b, "B")
    white_cfg, white_side = (bot_b, "B") if a_is_black else (bot_a, "A")

    board = RenjuBoard()
    turns: list[TurnRecord] = []
    opening_arg: Optional[str] = None
    opening_name: Optional[str] = None
    opening_moves_list: list[list[int]] = []

    if opening is not None:
        opening_arg = opening.to_cli_arg()
        opening_name = opening.name
        opening_moves_list = [[r, c] for r, c in opening.moves]
        for idx, (r, c) in enumerate(opening.moves, start=1):
            mover_color = board.next_stone.label
            res = board.play(r, c)
            if res.outcome != MoveOutcome.ONGOING:
                raise ValueError(f"Invalid opening {opening.name}: {res.reason}")
            turns.append(
                TurnRecord(
                    turn=idx,
                    color=mover_color,
                    side="OPENING",
                    row=r,
                    col=c,
                    is_opening=True,
                    time_ms=0.0,
                    metrics=None,
                )
            )

    record = GameRecord(
        game_index=game_index,
        black_side=black_side,
        white_side=white_side,
        black_name=black_cfg.display_name,
        white_name=white_cfg.display_name,
        opening_name=opening_name,
        opening_moves=opening_moves_list,
        moves=turns,
    )

    def emit(event: dict[str, Any]) -> None:
        if on_event is not None:
            on_event({**event, "game_index": game_index})

    emit(
        {
            "type": "game_start",
            "black_name": black_cfg.display_name,
            "white_name": white_cfg.display_name,
            "opening_name": opening_name,
            "opening_moves": opening_moves_list,
        }
    )
    for t_rec in turns:
        emit(
            {
                "type": "move",
                "turn": t_rec.turn,
                "row": t_rec.row,
                "col": t_rec.col,
                "color": t_rec.color,
                "time_ms": 0.0,
                "opening": True,
            }
        )

    def emit_turn(t_rec: TurnRecord) -> None:
        emit(
            {
                "type": "move",
                "turn": t_rec.turn,
                "row": t_rec.row,
                "col": t_rec.col,
                "color": t_rec.color,
                "time_ms": t_rec.time_ms,
            }
        )

    def set_winner(color: Optional[Stone], reason: str, detail: str = "") -> GameRecord:
        record.reason = reason
        record.detail = detail
        if color == Stone.BLACK:
            record.winner = black_side
            record.winner_color = "BLACK"
            record.winner_name = black_cfg.display_name
        elif color == Stone.WHITE:
            record.winner = white_side
            record.winner_color = "WHITE"
            record.winner_name = white_cfg.display_name
        else:
            record.winner = None
            record.winner_color = None
            record.winner_name = None
        record.blunder_turns = detect_blunders(record.moves)
        return record

    black_proc: Optional[BotProcess] = None
    white_proc: Optional[BotProcess] = None
    try:
        try:
            black_proc = black_cfg.launch(opening_arg)
        except OSError as exc:
            return set_winner(Stone.WHITE, REASON_CRASH, f"Failed to launch BLACK: {exc}")

        try:
            white_proc = white_cfg.launch(opening_arg)
        except OSError as exc:
            return set_winner(Stone.BLACK, REASON_CRASH, f"Failed to launch WHITE: {exc}")

        procs: dict[Stone, BotProcess] = {
            Stone.BLACK: black_proc,
            Stone.WHITE: white_proc,
        }
        sides: dict[Stone, str] = {
            Stone.BLACK: black_side,
            Stone.WHITE: white_side,
        }

        # Spec §4.2: send "0" to Black (first mover) and "1" to White (second mover).
        # Send the waiting bot's role line first, then the active bot's role line right before timing.
        first_to_act = board.next_stone
        waiting_stone = first_to_act.opponent()
        role_code = {Stone.BLACK: "0", Stone.WHITE: "1"}

        if not procs[waiting_stone].send_line(role_code[waiting_stone]):
            return set_winner(
                waiting_stone.opponent(),
                REASON_CRASH,
                f"Failed to send role '{role_code[waiting_stone]}' to {waiting_stone.label}",
            )

        if not procs[first_to_act].send_line(role_code[first_to_act]):
            return set_winner(
                first_to_act.opponent(),
                REASON_CRASH,
                f"Failed to send role '{role_code[first_to_act]}' to {first_to_act.label}",
            )

        while True:
            mover = board.next_stone
            opponent = mover.opponent()
            mover_proc = procs[mover]
            opp_proc = procs[opponent]
            turn_num = len(board.moves) + 1

            read_res = mover_proc.read_move(time_limit_ms)
            if read_res.status != "OK":
                # Record a synthetic move entry only for timing/timeout accounting if needed
                if read_res.status == REASON_TIMEOUT:
                    turns.append(
                        TurnRecord(
                            turn=turn_num,
                            color=mover.label,
                            side=sides[mover],
                            row=-1,
                            col=-1,
                            is_opening=False,
                            time_ms=read_res.elapsed_ms,
                            metrics=None,
                        )
                    )
                    emit_turn(turns[-1])
                return set_winner(opponent, read_res.status, read_res.detail)

            assert read_res.move is not None
            r, c = read_res.move
            metrics = mover_proc.pop_turn_metrics((r, c))

            move_res = board.play(r, c, mover)
            turns.append(
                TurnRecord(
                    turn=turn_num,
                    color=mover.label,
                    side=sides[mover],
                    row=r,
                    col=c,
                    is_opening=False,
                    time_ms=read_res.elapsed_ms,
                    metrics=metrics,
                )
            )
            emit_turn(turns[-1])

            if move_res.outcome == MoveOutcome.BLACK_WIN:
                return set_winner(Stone.BLACK, REASON_FIVE_IN_A_ROW, move_res.reason)
            if move_res.outcome == MoveOutcome.WHITE_WIN:
                return set_winner(Stone.WHITE, REASON_FIVE_IN_A_ROW, move_res.reason)
            if move_res.outcome == MoveOutcome.DRAW:
                return set_winner(None, REASON_DRAW, move_res.reason)
            if move_res.outcome == MoveOutcome.FORBIDDEN_BLACK:
                return set_winner(Stone.WHITE, REASON_FORBIDDEN_BLACK, move_res.reason)
            if move_res.outcome == MoveOutcome.INVALID_MOVE:
                return set_winner(opponent, REASON_INVALID_MOVE, move_res.reason)

            # Game continues: forward move to the opponent
            if not opp_proc.send_line(f"PLAYER, {r}, {c}"):
                return set_winner(
                    mover,
                    REASON_CRASH,
                    f"Failed to send move ({r}, {c}) to {opponent.label}",
                )
    finally:
        if black_proc is not None:
            black_proc.close()
        if white_proc is not None:
            white_proc.close()


@dataclass
class BotMatchSummary:
    side: str  # "A" or "B"
    name: str
    games: int = 0
    wins: int = 0
    losses: int = 0
    draws: int = 0
    black_games: int = 0
    black_wins: int = 0
    black_losses: int = 0
    black_draws: int = 0
    white_games: int = 0
    white_wins: int = 0
    white_losses: int = 0
    white_draws: int = 0
    turn_times_ms: list[float] = field(default_factory=list)
    warn_turns: int = 0
    timeouts: int = 0
    forbidden_losses: int = 0
    crashes: int = 0
    invalid_moves: int = 0
    depths: list[float] = field(default_factory=list)
    candidates: list[float] = field(default_factory=list)
    nps_values: list[float] = field(default_factory=list)

    @property
    def win_rate(self) -> float:
        return (self.wins / self.games * 100.0) if self.games else 0.0

    @property
    def score_rate(self) -> float:
        return ((self.wins + 0.5 * self.draws) / self.games * 100.0) if self.games else 0.0

    @property
    def black_win_rate(self) -> float:
        return (self.black_wins / self.black_games * 100.0) if self.black_games else 0.0

    @property
    def white_win_rate(self) -> float:
        return (self.white_wins / self.white_games * 100.0) if self.white_games else 0.0

    @property
    def avg_time_ms(self) -> float:
        return (
            sum(self.turn_times_ms) / len(self.turn_times_ms)
            if self.turn_times_ms
            else 0.0
        )

    @property
    def max_time_ms(self) -> float:
        return max(self.turn_times_ms) if self.turn_times_ms else 0.0

    @property
    def avg_depth(self) -> Optional[float]:
        return (sum(self.depths) / len(self.depths)) if self.depths else None

    @property
    def avg_candidates(self) -> Optional[float]:
        return (sum(self.candidates) / len(self.candidates)) if self.candidates else None

    @property
    def avg_nps(self) -> Optional[float]:
        return (sum(self.nps_values) / len(self.nps_values)) if self.nps_values else None


# Two-sided 95% Student-t critical values for degrees of freedom 1..30 (N > 30 uses 1.96)
_T_CRIT_95: tuple[float, ...] = (
    0.0,
    12.706, 4.303, 3.182, 2.776, 2.571,
    2.447, 2.365, 2.306, 2.262, 2.228,
    2.201, 2.179, 2.160, 2.145, 2.131,
    2.120, 2.110, 2.101, 2.093, 2.086,
    2.080, 2.074, 2.069, 2.064, 2.060,
    2.056, 2.052, 2.048, 2.045, 2.042,
)
_PENTANOMIAL_SCORES: tuple[float, ...] = (0.0, 0.25, 0.5, 0.75, 1.0)


def elo_to_score(elo: float) -> float:
    """Convert a logistic Elo difference to expected score in (0, 1)."""
    return 1.0 / (1.0 + 10.0 ** (-elo / 400.0))


def score_to_elo(score: float) -> float:
    """Convert a win/expected score in [0, 1] to logistic Elo."""
    if score <= 0.0:
        return -math.inf
    if score >= 1.0:
        return math.inf
    return 400.0 * math.log10(score / (1.0 - score))


def _t_multiplier_95(n_pairs: int) -> float:
    if n_pairs > 30:
        return 1.96
    df = max(1, n_pairs - 1)
    return _T_CRIT_95[df] if df < len(_T_CRIT_95) else 1.96


@dataclass(frozen=True)
class PentanomialStats:
    """Pentanomial pair statistics from Bot A's perspective."""

    pairs: int
    ll: int
    ld: int
    wl_dd: int
    wd: int
    ww: int
    mean: float
    variance: float
    se: float
    elo: float
    elo_low_95: float
    elo_high_95: float
    los: float  # Likelihood of Superiority in [0.0, 1.0]

    @property
    def counts(self) -> tuple[int, int, int, int, int]:
        return (self.ll, self.ld, self.wl_dd, self.wd, self.ww)


@dataclass(frozen=True)
class SprtConfig:
    """Fishtest pentanomial SPRT configuration."""

    elo0: float = 0.0
    elo1: float = 35.0
    alpha: float = 0.05
    beta: float = 0.10

    @property
    def lower_bound(self) -> float:
        return math.log(self.beta / (1.0 - self.alpha))

    @property
    def upper_bound(self) -> float:
        return math.log((1.0 - self.beta) / self.alpha)


@dataclass(frozen=True)
class SprtResult:
    """Result of evaluating a Fishtest pentanomial SPRT."""

    elo0: float
    elo1: float
    alpha: float
    beta: float
    llr: float
    lower_bound: float
    upper_bound: float
    decision: str  # "H1 accepted", "H0 accepted", or "inconclusive"
    pairs_evaluated: int


def compute_pentanomial_from_counts(
    ll: int,
    ld: int,
    wl_dd: int,
    wd: int,
    ww: int,
) -> Optional[PentanomialStats]:
    """Compute pentanomial mean, variance, SE, Elo ± 95% CI, and LOS from bucket counts."""
    counts = (ll, ld, wl_dd, wd, ww)
    n_pairs = sum(counts)
    if n_pairs <= 0:
        return None

    mu = sum(v * c for v, c in zip(_PENTANOMIAL_SCORES, counts)) / n_pairs
    if n_pairs > 1:
        variance = (
            sum(c * ((v - mu) ** 2) for v, c in zip(_PENTANOMIAL_SCORES, counts))
            / (n_pairs - 1)
        )
        se = math.sqrt(variance / n_pairs)
    else:
        variance = 0.0
        se = 0.0

    t_mult = _t_multiplier_95(n_pairs)
    score_low = max(0.0, mu - t_mult * se)
    score_high = min(1.0, mu + t_mult * se)

    elo = score_to_elo(mu)
    elo_low = score_to_elo(score_low)
    elo_high = score_to_elo(score_high)

    if se > 0.0:
        z = (mu - 0.5) / se
        los = 0.5 * (1.0 + math.erf(z / math.sqrt(2.0)))
    elif mu > 0.5:
        los = 1.0
    elif mu < 0.5:
        los = 0.0
    else:
        los = 0.5

    return PentanomialStats(
        pairs=n_pairs,
        ll=ll,
        ld=ld,
        wl_dd=wl_dd,
        wd=wd,
        ww=ww,
        mean=mu,
        variance=variance,
        se=se,
        elo=elo,
        elo_low_95=elo_low,
        elo_high_95=elo_high,
        los=los,
    )


def _game_score_a(game: GameRecord) -> float:
    if game.winner == "A":
        return 1.0
    if game.winner == "B":
        return 0.0
    return 0.5


def compute_pentanomial(games: list[GameRecord]) -> Optional[PentanomialStats]:
    """Compute pentanomial stats over consecutive color-swapped pairs (2k, 2k+1)."""
    ordered = sorted(games, key=lambda g: g.game_index)
    ll = ld = wl_dd = wd = ww = 0
    for idx in range(0, len(ordered) - 1, 2):
        g1 = ordered[idx]
        g2 = ordered[idx + 1]
        if g1.black_side == g2.black_side:
            continue
        if g1.opening_name != g2.opening_name:
            continue
        pair_score = _game_score_a(g1) + _game_score_a(g2)
        if pair_score == 0.0:
            ll += 1
        elif pair_score == 0.5:
            ld += 1
        elif pair_score == 1.0:
            wl_dd += 1
        elif pair_score == 1.5:
            wd += 1
        else:
            ww += 1
    return compute_pentanomial_from_counts(ll, ld, wl_dd, wd, ww)


def compute_sprt_llr(
    ll: int,
    ld: int,
    wl_dd: int,
    wd: int,
    ww: int,
    elo0: float = 0.0,
    elo1: float = 35.0,
) -> float:
    """Compute Fishtest-style pentanomial log-likelihood ratio (LLR)."""
    counts = (ll, ld, wl_dd, wd, ww)
    n_pairs = sum(counts)
    if n_pairs <= 0:
        return 0.0

    # Regularize zero buckets with 0.5 pseudo-count to avoid degenerate zero variance.
    reg = [float(c) if c > 0 else 0.5 for c in counts]
    reg_total = sum(reg)
    probs = [r / reg_total for r in reg]

    mu_hat = sum(p * v for p, v in zip(probs, _PENTANOMIAL_SCORES))
    var_hat = sum(p * ((v - mu_hat) ** 2) for p, v in zip(probs, _PENTANOMIAL_SCORES))
    if var_hat <= 0.0:
        return 0.0

    mu0 = elo_to_score(elo0)
    mu1 = elo_to_score(elo1)
    num = var_hat + (mu_hat - mu0) ** 2
    den = var_hat + (mu_hat - mu1) ** 2
    return 0.5 * n_pairs * math.log(num / den)


def evaluate_sprt(
    penta: PentanomialStats,
    config: SprtConfig,
) -> SprtResult:
    """Evaluate SPRT LLR and decision against [A, B] bounds."""
    llr = compute_sprt_llr(
        penta.ll,
        penta.ld,
        penta.wl_dd,
        penta.wd,
        penta.ww,
        elo0=config.elo0,
        elo1=config.elo1,
    )
    a_bound = config.lower_bound
    b_bound = config.upper_bound
    if llr >= b_bound:
        decision = "H1 accepted"
    elif llr <= a_bound:
        decision = "H0 accepted"
    else:
        decision = "inconclusive"
    return SprtResult(
        elo0=config.elo0,
        elo1=config.elo1,
        alpha=config.alpha,
        beta=config.beta,
        llr=llr,
        lower_bound=a_bound,
        upper_bound=b_bound,
        decision=decision,
        pairs_evaluated=penta.pairs,
    )


@dataclass
class MatchReport:
    bot_a: BotMatchSummary
    bot_b: BotMatchSummary
    games: list[GameRecord]
    reason_counts: dict[str, int]
    warn_ms: int
    time_limit_ms: int
    opening_mode: str
    pentanomial: Optional[PentanomialStats] = None
    sprt: Optional[SprtResult] = None


def aggregate_match(
    bot_a_name: str,
    bot_b_name: str,
    games: list[GameRecord],
    warn_ms: int = 1800,
    time_limit_ms: int = 2000,
    opening_mode: str = "none",
    sprt_config: Optional[SprtConfig] = None,
) -> MatchReport:
    """Aggregate game records into comprehensive per-bot and overall statistics."""
    summaries = {
        "A": BotMatchSummary(side="A", name=bot_a_name),
        "B": BotMatchSummary(side="B", name=bot_b_name),
    }
    reason_counts: dict[str, int] = {r: 0 for r in ALL_END_REASONS}

    for g in games:
        reason_counts[g.reason] = reason_counts.get(g.reason, 0) + 1
        black_s = summaries[g.black_side]
        white_s = summaries[g.white_side]
        black_s.games += 1
        black_s.black_games += 1
        white_s.games += 1
        white_s.white_games += 1

        if g.winner == g.black_side:
            black_s.wins += 1
            black_s.black_wins += 1
            white_s.losses += 1
            white_s.white_losses += 1
            loser = white_s
        elif g.winner == g.white_side:
            white_s.wins += 1
            white_s.white_wins += 1
            black_s.losses += 1
            black_s.black_losses += 1
            loser = black_s
        else:
            black_s.draws += 1
            black_s.black_draws += 1
            white_s.draws += 1
            white_s.white_draws += 1
            loser = None

        if loser is not None:
            if g.reason == REASON_TIMEOUT:
                loser.timeouts += 1
            elif g.reason == REASON_FORBIDDEN_BLACK:
                loser.forbidden_losses += 1
            elif g.reason == REASON_CRASH:
                loser.crashes += 1
            elif g.reason == REASON_INVALID_MOVE:
                loser.invalid_moves += 1

        for mv in g.moves:
            if mv.is_opening or mv.side not in summaries:
                continue
            s = summaries[mv.side]
            s.turn_times_ms.append(mv.time_ms)
            if warn_ms > 0 and mv.time_ms >= warn_ms:
                s.warn_turns += 1
            if isinstance(mv.metrics, dict):
                depth = mv.metrics.get("depth")
                if isinstance(depth, (int, float)) and not isinstance(depth, bool):
                    s.depths.append(float(depth))
                cands = mv.metrics.get("candidates")
                if isinstance(cands, (int, float)) and not isinstance(cands, bool):
                    s.candidates.append(float(cands))
                nps = mv.metrics.get("nps")
                if isinstance(nps, (int, float)) and not isinstance(nps, bool):
                    s.nps_values.append(float(nps))

    penta = compute_pentanomial(games)
    sprt_result = (
        evaluate_sprt(penta, sprt_config)
        if (sprt_config is not None and penta is not None)
        else None
    )

    return MatchReport(
        bot_a=summaries["A"],
        bot_b=summaries["B"],
        games=games,
        reason_counts=reason_counts,
        warn_ms=warn_ms,
        time_limit_ms=time_limit_ms,
        opening_mode=opening_mode,
        pentanomial=penta,
        sprt=sprt_result,
    )


def build_match_schedule(
    num_games: Optional[int],
    swap: bool,
    opening_mode: str,
    openings: Optional[Sequence[Opening]] = None,
    *,
    opening_offset: Optional[int] = None,
) -> list[tuple[bool, Optional[Opening]]]:
    """Return a list of (a_is_black, opening_or_none) tuples for the match."""
    schedule: list[tuple[bool, Optional[Opening]]] = []
    if opening_offset is not None and (
        opening_offset < 0
        or opening_mode not in ("suite", "rif26", "file")
        or not swap
        or num_games is None
        or num_games <= 0
        or num_games % 2
    ):
        raise ValueError(
            "opening offset requires a non-negative offset, an opening suite, "
            "and a positive even number of color-swapped games"
        )
    if opening_mode in ("suite", "rif26", "file"):
        if opening_mode == "file":
            if not openings:
                raise ValueError("opening_mode='file' requires a non-empty openings sequence")
            suite: Sequence[Opening] = openings
        else:
            suite = OPENING_SUITE_26 if opening_mode == "rif26" else OPENING_SUITE_10
        total = (2 * len(suite)) if num_games is None else num_games
        start = 0 if opening_offset is None else opening_offset
        if opening_offset is not None and start + total // 2 > len(suite):
            raise ValueError("opening offset and game count exceed the opening suite size")
        for idx in range(total):
            if swap:
                opening = suite[(start + idx // 2) % len(suite)]
                a_is_black = (idx % 2) == 0
            else:
                opening = suite[idx % len(suite)]
                a_is_black = True
            schedule.append((a_is_black, opening))
    else:
        total = 2 if num_games is None else num_games
        for idx in range(total):
            a_is_black = (idx % 2 == 0) if swap else True
            schedule.append((a_is_black, None))
    return schedule


def _fmt_opt_float(val: Optional[float], decimals: int = 1) -> str:
    if val is None:
        return "-"
    return f"{val:,.{decimals}f}"


def _fmt_elo(val: float) -> str:
    if math.isinf(val):
        return "+inf" if val > 0 else "-inf"
    return f"{val:+.1f}"


def _fmt_elo_ci(penta: PentanomialStats) -> str:
    if math.isfinite(penta.elo_low_95) and math.isfinite(penta.elo_high_95):
        half_width = 0.5 * (penta.elo_high_95 - penta.elo_low_95)
        return (
            f"{_fmt_elo(penta.elo)} +/- {half_width:.1f} "
            f"(95% CI: [{_fmt_elo(penta.elo_low_95)}, {_fmt_elo(penta.elo_high_95)}])"
        )
    return (
        f"{_fmt_elo(penta.elo)} "
        f"(95% CI: [{_fmt_elo(penta.elo_low_95)}, {_fmt_elo(penta.elo_high_95)}])"
    )


def format_text_summary(report: MatchReport) -> str:
    """Format a human-readable console summary of match results."""
    a, b = report.bot_a, report.bot_b
    lines: list[str] = []
    lines.append("=" * 76)
    lines.append(
        f"ARENA SUMMARY: {a.name} (A) vs {b.name} (B) | "
        f"Games={len(report.games)} | Opening={report.opening_mode} | "
        f"Limit={report.time_limit_ms}ms | Warn>={report.warn_ms}ms"
    )
    lines.append("=" * 76)

    for s in (a, b):
        lines.append(
            f"[{s.side}] {s.name}: "
            f"{s.wins}W-{s.losses}L-{s.draws}D "
            f"(Win {s.win_rate:.1f}%, Score {s.score_rate:.1f}%) | "
            f"Black {s.black_wins}-{s.black_losses}-{s.black_draws} ({s.black_win_rate:.1f}%) | "
            f"White {s.white_wins}-{s.white_losses}-{s.white_draws} ({s.white_win_rate:.1f}%)"
        )
        telemetry = (
            f"    Time: avg={s.avg_time_ms:.1f}ms, max={s.max_time_ms:.1f}ms, "
            f"warn(>={report.warn_ms}ms)={s.warn_turns}, timeouts={s.timeouts}, "
            f"forbidden={s.forbidden_losses}, invalid={s.invalid_moves}, crash={s.crashes}"
        )
        if s.depths or s.candidates or s.nps_values:
            telemetry += (
                f" | Debug: avg_depth={_fmt_opt_float(s.avg_depth, 2)}, "
                f"avg_cands={_fmt_opt_float(s.avg_candidates, 1)}, "
                f"avg_nps={_fmt_opt_float(s.avg_nps, 0)}"
            )
        lines.append(telemetry)

    if report.pentanomial is not None:
        p = report.pentanomial
        lines.append(
            f"Pentanomial (A vs B, N={p.pairs} pairs): "
            f"LL={p.ll}, LD={p.ld}, WL/DD={p.wl_dd}, WD={p.wd}, WW={p.ww}"
        )
        lines.append(
            f"Elo (A vs B): {_fmt_elo_ci(p)} | LOS: {p.los * 100.0:.1f}%"
        )

    if report.sprt is not None:
        sp = report.sprt
        lines.append(
            f"SPRT (Elo0={sp.elo0:.1f}, Elo1={sp.elo1:.1f}, "
            f"alpha={sp.alpha:.2f}, beta={sp.beta:.2f}): "
            f"LLR={sp.llr:+.2f} [{sp.lower_bound:+.2f}, {sp.upper_bound:+.2f}] "
            f"-> {sp.decision}"
        )

    reason_parts = [f"{r}={report.reason_counts.get(r, 0)}" for r in ALL_END_REASONS]
    lines.append("End Reasons: " + ", ".join(reason_parts))
    lines.append("=" * 76)
    return "\n".join(lines)


def format_markdown_summary(report: MatchReport) -> str:
    """Format a ready-to-paste GitHub Markdown table for docs/experiments/."""
    a, b = report.bot_a, report.bot_b
    has_debug = any(
        s.depths or s.candidates or s.nps_values for s in (a, b)
    )

    lines: list[str] = []
    lines.append(
        f"### Match Result: `{a.name}` vs `{b.name}` "
        f"({len(report.games)} games, opening=`{report.opening_mode}`, limit=`{report.time_limit_ms}ms`)"
    )
    lines.append("")

    headers = [
        "Bot",
        "W-L-D",
        "Win Rate",
        "Black (W-L-D / %)",
        "White (W-L-D / %)",
        "Avg Time (ms)",
        "Max Time (ms)",
        f">={report.warn_ms}ms Warn",
        "Timeouts / Foul / Crash",
    ]
    if has_debug:
        headers.extend(["Avg Depth", "Avg Cands", "Avg NPS"])

    lines.append("| " + " | ".join(headers) + " |")
    lines.append("| " + " | ".join(["---"] * len(headers)) + " |")

    for s in (a, b):
        row = [
            f"**{s.name}** ({s.side})",
            f"{s.wins}-{s.losses}-{s.draws}",
            f"{s.win_rate:.1f}%",
            f"{s.black_wins}-{s.black_losses}-{s.black_draws} ({s.black_win_rate:.1f}%)",
            f"{s.white_wins}-{s.white_losses}-{s.white_draws} ({s.white_win_rate:.1f}%)",
            f"{s.avg_time_ms:.1f}",
            f"{s.max_time_ms:.1f}",
            str(s.warn_turns),
            f"{s.timeouts} / {s.forbidden_losses} / {s.crashes + s.invalid_moves}",
        ]
        if has_debug:
            row.extend(
                [
                    _fmt_opt_float(s.avg_depth, 2),
                    _fmt_opt_float(s.avg_candidates, 1),
                    _fmt_opt_float(s.avg_nps, 0),
                ]
            )
        lines.append("| " + " | ".join(row) + " |")

    if report.pentanomial is not None:
        p = report.pentanomial
        lines.append("")
        lines.append(
            f"- **Pentanomial** (`{a.name}` vs `{b.name}`, {p.pairs} pairs): "
            f"`LL={p.ll}, LD={p.ld}, WL/DD={p.wl_dd}, WD={p.wd}, WW={p.ww}`"
        )
        lines.append(
            f"- **Elo**: `{_fmt_elo_ci(p)}` | **LOS**: `{p.los * 100.0:.1f}%`"
        )
    if report.sprt is not None:
        sp = report.sprt
        lines.append(
            f"- **SPRT** (`Elo0={sp.elo0:.1f}`, `Elo1={sp.elo1:.1f}`, "
            f"`alpha={sp.alpha:.2f}`, `beta={sp.beta:.2f}`): "
            f"`LLR={sp.llr:+.2f}` in `[{sp.lower_bound:+.2f}, {sp.upper_bound:+.2f}]` "
            f"-> **{sp.decision}**"
        )

    lines.append("")
    lines.append("| End Reason | Count |")
    lines.append("| --- | --- |")
    for reason in ALL_END_REASONS:
        lines.append(f"| `{reason}` | {report.reason_counts.get(reason, 0)} |")

    return "\n".join(lines)


def write_jsonl(path: str | Path, games: list[GameRecord]) -> None:
    """Save full game records to a JSONL file."""
    out_path = Path(path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with out_path.open("w", encoding="utf-8") as fh:
        for game in games:
            fh.write(json.dumps(game.to_dict(), ensure_ascii=False) + "\n")


class ExperimentPublisher:
    """Streams arena events to the web server from a background thread.

    Network failures never affect the match (events are dropped after a warning),
    and posting happens off the game thread so bot timing is never perturbed.
    """

    def __init__(self, server_url: str, experiment_id: str, token: Optional[str] = None) -> None:
        self._url = f"{server_url.rstrip('/')}/api/experiments/{experiment_id}/events"
        self._token = token
        self._queue: queue.Queue[Optional[dict[str, Any]]] = queue.Queue()
        self._warned = False
        self._thread = threading.Thread(target=self._worker, name="arena-publisher", daemon=True)
        self._thread.start()

    def publish(self, event: dict[str, Any]) -> None:
        self._queue.put(event)

    def close(self, timeout_s: float = 5.0) -> None:
        self._queue.put(None)
        self._thread.join(timeout=timeout_s)

    def _worker(self) -> None:
        while True:
            event = self._queue.get()
            if event is None:
                return
            headers = {"Content-Type": "application/json"}
            if self._token:
                headers["X-Publish-Token"] = self._token
            req = urllib.request.Request(
                self._url, data=json.dumps(event).encode("utf-8"), headers=headers, method="POST"
            )
            try:
                with urllib.request.urlopen(req, timeout=3.0) as resp:
                    resp.read()
            except Exception as exc:  # noqa: BLE001 - publishing is best effort
                if not self._warned:
                    self._warned = True
                    print(f"[publish] warning: {exc}; further failures are silent", file=sys.stderr, flush=True)


def run_match(
    bot_a: BotConfig,
    bot_b: BotConfig,
    num_games: Optional[int] = None,
    swap: bool = True,
    opening_mode: str = "none",
    time_limit_ms: int = 2000,
    warn_ms: int = 1800,
    out_jsonl: Optional[str] = None,
    quiet: bool = False,
    publisher: Optional["ExperimentPublisher"] = None,
    workers: int = 1,
    sprt: Optional[SprtConfig] = None,
    max_games: int = 0,
    openings_file: Optional[str] = None,
    opening_offset: Optional[int] = None,
) -> MatchReport:
    """Execute a full match and return the aggregated MatchReport."""
    worker_count = max(1, int(workers))
    if sprt is not None:
        effective_games: Optional[int] = (
            max_games if max_games > 0 else (num_games if num_games is not None else 208)
        )
    else:
        effective_games = num_games

    loaded_openings: Optional[list[Opening]] = None
    if opening_mode == "file" or (openings_file is not None and opening_mode == "none"):
        opening_mode = "file"
        loaded_openings = load_openings_file(openings_file or DEFAULT_OPENINGS_FILE)

    schedule = build_match_schedule(
        effective_games, swap, opening_mode, openings=loaded_openings,
        opening_offset=opening_offset,
    )
    total_scheduled = len(schedule)
    games: list[GameRecord] = []

    if publisher is not None:
        publisher.publish(
            {
                "type": "start",
                "name_a": bot_a.display_name,
                "name_b": bot_b.display_name,
                "total_games": total_scheduled,
                "time_limit_ms": time_limit_ms,
            }
        )

    indexed = [
        (idx, a_is_black, opening)
        for idx, (a_is_black, opening) in enumerate(schedule, start=1)
    ]
    work_units: list[list[tuple[int, bool, Optional[Opening]]]] = []
    if swap:
        for i in range(0, len(indexed), 2):
            work_units.append(indexed[i : i + 2])
    else:
        for item in indexed:
            work_units.append([item])

    state_lock = threading.Lock()
    on_event = publisher.publish if publisher is not None else None

    def _run_unit(
        unit: list[tuple[int, bool, Optional[Opening]]],
    ) -> list[GameRecord]:
        unit_records: list[GameRecord] = []
        for idx, a_is_black, opening in unit:
            rec = play_game(
                game_index=idx,
                bot_a=bot_a,
                bot_b=bot_b,
                a_is_black=a_is_black,
                time_limit_ms=time_limit_ms,
                opening=opening,
                on_event=on_event,
            )
            unit_records.append(rec)
            if publisher is not None:
                publisher.publish(
                    {
                        "type": "game_end",
                        "game_index": idx,
                        "winner_name": rec.winner_name,
                        "reason": str(rec.reason),
                    }
                )
            if not quiet:
                op_label = f" [{rec.opening_name}]" if rec.opening_name else ""
                win_label = (
                    f"{rec.winner_name} ({rec.winner_color})"
                    if rec.winner_name
                    else "DRAW"
                )
                with state_lock:
                    print(
                        f"Game {idx:02d}/{total_scheduled:02d}{op_label}: "
                        f"B={rec.black_name} vs W={rec.white_name} -> "
                        f"{win_label} [{rec.reason}] ({len(rec.moves)} moves)",
                        flush=True,
                    )
        return unit_records

    def _check_sprt_stop() -> bool:
        if sprt is None:
            return False
        penta = compute_pentanomial(games)
        if penta is None:
            return False
        sp = evaluate_sprt(penta, sprt)
        if sp.decision != "inconclusive":
            if not quiet:
                print(
                    f"[SPRT] Early stop after {penta.pairs} pairs: "
                    f"LLR={sp.llr:+.2f} [{sp.lower_bound:+.2f}, {sp.upper_bound:+.2f}] "
                    f"-> {sp.decision}",
                    flush=True,
                )
            return True
        return False

    if worker_count == 1:
        for unit in work_units:
            unit_records = _run_unit(unit)
            games.extend(unit_records)
            if _check_sprt_stop():
                break
    else:
        unit_iter = iter(work_units)
        stop_submitting = False
        with concurrent.futures.ThreadPoolExecutor(max_workers=worker_count) as pool:
            in_flight: set[concurrent.futures.Future[list[GameRecord]]] = set()
            for _ in range(worker_count):
                nxt = next(unit_iter, None)
                if nxt is None:
                    break
                in_flight.add(pool.submit(_run_unit, nxt))

            while in_flight:
                done, in_flight = concurrent.futures.wait(
                    in_flight,
                    return_when=concurrent.futures.FIRST_COMPLETED,
                )
                for fut in done:
                    unit_records = fut.result()
                    with state_lock:
                        games.extend(unit_records)
                        if not stop_submitting and _check_sprt_stop():
                            stop_submitting = True
                while not stop_submitting and len(in_flight) < worker_count:
                    nxt = next(unit_iter, None)
                    if nxt is None:
                        break
                    in_flight.add(pool.submit(_run_unit, nxt))

    games.sort(key=lambda g: g.game_index)

    if publisher is not None:
        publisher.publish({"type": "end"})
        publisher.close()

    if out_jsonl:
        write_jsonl(out_jsonl, games)

    return aggregate_match(
        bot_a_name=bot_a.display_name,
        bot_b_name=bot_b.display_name,
        games=games,
        warn_ms=warn_ms,
        time_limit_ms=time_limit_ms,
        opening_mode=opening_mode,
        sprt_config=sprt,
    )


# Preset defaults (explicit CLI flags still win).
# stc: nodes fixed on both sides, bots' own clocks relaxed so only the node budget limits search.
#      Bots run single-threaded without pondering, so each game uses one core and results do not
#      depend on machine load; workers default to one per logical core minus one.
# ltc: real 1650ms hard limit, 2 search threads per bot; with pondering both bots search at once,
#      so 2 workers keep the total thread count at the core count.
PRESETS: dict[str, dict[str, Any]] = {
    "stc": {
        "nodes": 200_000,
        "time_limit_ms": 20000,
        "warn_ms": 20000,
        "workers": max(1, (os.cpu_count() or 2) - 1),
        "sprt": True,
        "opening_mode": "file",
        "openings_file": DEFAULT_OPENINGS_FILE,
        "elo0": 0.0,
        "elo1": 10.0,
        "max_games": 1000,
    },
    "ltc": {
        "time_limit_ms": 2000,
        "workers": 2,
        "sprt": True,
        "opening_mode": "file",
        "openings_file": DEFAULT_OPENINGS_FILE,
        "elo0": 0.0,
        "elo1": 10.0,
        "max_games": 600,
    },
}
# Extra stdin-bot options applied by a preset when absent; each entry is (flag, *values).
PRESET_BOT_ARGS: dict[str, tuple[tuple[str, ...], ...]] = {
    "stc": (
        ("--time-ms", "20000"),
        ("--soft-time-ms", "20000"),
        ("--threads", "1"),
        ("--no-ponder",),
    ),
    "ltc": (("--time-ms", "1650"), ("--threads", "2")),
}

_FLAG_SUPPORT: dict[tuple[str, str], bool] = {}


def _bot_supports(executable: str, option: tuple[str, ...]) -> bool:
    """True only when the bot exits with returncode 0 and does not reject the option as unknown."""
    key = (executable, option[0])
    if key not in _FLAG_SUPPORT:
        try:
            proc = subprocess.run(
                [executable, *option], input="", capture_output=True, text=True, timeout=10,
                creationflags=NO_WINDOW,
            )
            combined = (proc.stdout + proc.stderr).lower()
            _FLAG_SUPPORT[key] = proc.returncode == 0 and "unknown option" not in combined
        except (OSError, subprocess.TimeoutExpired):
            _FLAG_SUPPORT[key] = False
    return _FLAG_SUPPORT[key]


def _with_preset_args(
    args: tuple[str, ...],
    protocol: str,
    nodes: int,
    preset: Optional[str],
    executable: Optional[str] = None,
) -> tuple[str, ...]:
    """Append preset/--nodes flags to a stdin bot's args unless the user already set them.

    With `executable`, options the bot does not recognise are skipped.
    """
    if protocol != "stdin":
        return args
    extra: list[str] = []
    if preset is not None:
        for option in PRESET_BOT_ARGS[preset]:
            if option[0] in args:
                continue
            if executable is not None and not _bot_supports(executable, option):
                continue
            extra.extend(option)
    if nodes > 0 and "--nodes" not in args:
        extra.extend(["--nodes", str(nodes)])
    return (*args, *extra)


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="CLI Arena for 15x15 RIF Renju bots."
    )
    parser.add_argument("--bot-a", required=True, help="Path to Bot A executable")
    parser.add_argument("--bot-b", required=True, help="Path to Bot B executable")
    parser.add_argument(
        "--args-a",
        default="",
        help="Extra CLI arguments passed to Bot A (e.g. '--strategy v2 --debug')",
    )
    parser.add_argument(
        "--args-b",
        default="",
        help="Extra CLI arguments passed to Bot B (e.g. '--strategy v1 --debug')",
    )
    parser.add_argument(
        "--protocol-a",
        choices=("stdin", "pbrain"),
        default="stdin",
        help="Bot A protocol: course stdin protocol or Gomocup pbrain (default: stdin)",
    )
    parser.add_argument(
        "--protocol-b",
        choices=("stdin", "pbrain"),
        default="stdin",
        help="Bot B protocol (default: stdin)",
    )
    parser.add_argument(
        "--pbrain-timeout-ms",
        type=int,
        default=1650,
        help="INFO timeout_turn sent to pbrain engines (default: 1650)",
    )
    parser.add_argument(
        "--nodes",
        type=int,
        default=0,
        help="Fix '--nodes N' for stdin bots (CPU-load independent); 0 = off",
    )
    parser.add_argument(
        "--preset",
        choices=tuple(PRESETS),
        default=None,
        help="stc: fixed nodes both sides, SPRT, balanced openings; ltc: 1650ms, SPRT, balanced openings",
    )
    parser.add_argument("--name-a", default="", help="Display name for Bot A")
    parser.add_argument("--name-b", default="", help="Display name for Bot B")
    parser.add_argument(
        "--games",
        type=int,
        default=None,
        help="Number of games (default: 2, 20 with suite, 52 with rif26, 2*N with file)",
    )
    parser.add_argument(
        "--swap",
        action=argparse.BooleanOptionalAction,
        default=True,
        help="Swap Black/White colors each game (default: --swap)",
    )
    parser.add_argument(
        "--opening-suite",
        action="store_true",
        help="Run symmetric 3-move OPENING_SUITE_10 passing --opening to bots",
    )
    parser.add_argument(
        "--opening-mode",
        choices=("none", "suite", "rif26", "file"),
        default=None,
        help="Opening mode: 'none' (empty), 'suite' (OPENING_SUITE_10), 'rif26' (26 RIF openings), or 'file' (--openings-file)",
    )
    parser.add_argument(
        "--openings-file",
        default=None,
        help="Path to text file with one opening per line (default for stc/ltc: tools/openings/balanced.txt)",
    )
    parser.add_argument(
        "--opening-offset",
        type=int,
        default=None,
        help="Start at this zero-based opening pair; requires an even game count and no wrapping",
    )
    parser.add_argument(
        "--time-limit-ms",
        type=int,
        default=2000,
        help="Hard wall-clock turn timeout in ms (0 = unlimited, default: 2000)",
    )
    parser.add_argument(
        "--warn-ms",
        type=int,
        default=1800,
        help="Warn threshold for slow turns in ms (default: 1800)",
    )
    parser.add_argument(
        "--workers",
        type=int,
        default=1,
        help="Number of concurrent pair workers (default: 1, preset-dependent, clamped to >= 1)",
    )
    parser.add_argument(
        "--sprt",
        action=argparse.BooleanOptionalAction,
        default=False,
        help="Enable Fishtest pentanomial SPRT early stopping (--no-sprt overrides presets)",
    )
    parser.add_argument(
        "--elo0",
        type=float,
        default=0.0,
        help="SPRT H0 Elo bound (default: 0.0)",
    )
    parser.add_argument(
        "--elo1",
        type=float,
        default=35.0,
        help="SPRT H1 Elo bound (default: 35.0)",
    )
    parser.add_argument(
        "--alpha",
        type=float,
        default=0.05,
        help="SPRT Type I error rate alpha (default: 0.05)",
    )
    parser.add_argument(
        "--beta",
        type=float,
        default=0.10,
        help="SPRT Type II error rate beta (default: 0.10)",
    )
    parser.add_argument(
        "--max-games",
        type=int,
        default=0,
        help="Maximum games for SPRT (0 = use --games, or 208 if --sprt without --games)",
    )
    parser.add_argument(
        "--out",
        default=None,
        help="Optional output path to save full JSONL game records",
    )
    parser.add_argument(
        "--markdown",
        action="store_true",
        help="Print a ready-to-paste Markdown summary table",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress per-game progress lines",
    )
    parser.add_argument(
        "--publish",
        default=None,
        metavar="SERVER_URL",
        help="Stream live progress to a web server (e.g. http://127.0.0.1:8000, view at /experiments)",
    )
    parser.add_argument(
        "--experiment-id",
        default=None,
        help="Experiment id for --publish (default: exp-<timestamp>)",
    )
    parser.add_argument(
        "--publish-token",
        default=None,
        help="Shared secret matching the server's --publish-token",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    parser = build_arg_parser()
    pre, _ = parser.parse_known_args(argv)
    if pre.preset is not None:
        preset_defaults = dict(PRESETS[pre.preset])
        parser.set_defaults(**preset_defaults)
    ns = parser.parse_args(argv)

    if ns.opening_mode is not None:
        opening_mode = ns.opening_mode
    elif ns.openings_file is not None:
        opening_mode = "file"
    elif ns.opening_suite:
        opening_mode = "suite"
    else:
        opening_mode = "none"

    openings_file: Optional[str] = None
    if opening_mode == "file":
        openings_file = ns.openings_file or DEFAULT_OPENINGS_FILE

    if ns.games is not None and ns.games <= 0:
        parser.error("--games must be a positive integer")
    if ns.max_games < 0:
        parser.error("--max-games must be >= 0")
    if ns.time_limit_ms < 0:
        parser.error("--time-limit-ms must be >= 0")

    sprt_config: Optional[SprtConfig] = None
    if ns.sprt:
        if not ns.swap:
            parser.error("--sprt requires --swap")
        if ns.elo1 <= ns.elo0:
            parser.error("--elo1 must be greater than --elo0")
        if not (0.0 < ns.alpha < 1.0):
            parser.error("--alpha must be in (0, 1)")
        if not (0.0 < ns.beta < 1.0):
            parser.error("--beta must be in (0, 1)")
        sprt_config = SprtConfig(
            elo0=ns.elo0,
            elo1=ns.elo1,
            alpha=ns.alpha,
            beta=ns.beta,
        )

    workers = max(1, ns.workers)

    bot_a = BotConfig(
        executable=ns.bot_a,
        args=_with_preset_args(
            tuple(split_cli_args(ns.args_a)), ns.protocol_a, ns.nodes, ns.preset, ns.bot_a
        ),
        name=ns.name_a or "BotA",
        protocol=ns.protocol_a,
        timeout_turn_ms=ns.pbrain_timeout_ms,
    )
    bot_b = BotConfig(
        executable=ns.bot_b,
        args=_with_preset_args(
            tuple(split_cli_args(ns.args_b)), ns.protocol_b, ns.nodes, ns.preset, ns.bot_b
        ),
        name=ns.name_b or "BotB",
        protocol=ns.protocol_b,
        timeout_turn_ms=ns.pbrain_timeout_ms,
    )

    publisher: Optional[ExperimentPublisher] = None
    if ns.publish:
        exp_id = ns.experiment_id or time.strftime("exp-%m%d-%H%M%S")
        publisher = ExperimentPublisher(ns.publish, exp_id, ns.publish_token)
        print(f"Live view: {ns.publish.rstrip('/')}/experiments (id={exp_id})", flush=True)

    report = run_match(
        bot_a=bot_a,
        bot_b=bot_b,
        num_games=ns.games,
        swap=ns.swap,
        opening_mode=opening_mode,
        time_limit_ms=ns.time_limit_ms,
        warn_ms=ns.warn_ms,
        out_jsonl=ns.out,
        quiet=ns.quiet,
        publisher=publisher,
        workers=workers,
        sprt=sprt_config,
        max_games=ns.max_games,
        openings_file=openings_file,
        opening_offset=ns.opening_offset,
    )

    print(format_text_summary(report))
    if ns.markdown:
        print()
        print(format_markdown_summary(report))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
