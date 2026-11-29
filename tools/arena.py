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
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import queue
import re
import shlex
import subprocess
import sys
import threading
import time
from typing import Any, Callable, Optional
import urllib.request

try:
    from tools.renju_referee import (
        OPENING_SUITE_10,
        MoveOutcome,
        Opening,
        RenjuBoard,
        Stone,
    )
except ImportError:
    from renju_referee import (  # type: ignore[no-redef]
        OPENING_SUITE_10,
        MoveOutcome,
        Opening,
        RenjuBoard,
        Stone,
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
            black_proc = BotProcess(
                black_cfg.build_command(opening_arg),
                expect_debug=black_cfg.expects_debug,
            )
        except OSError as exc:
            return set_winner(Stone.WHITE, REASON_CRASH, f"Failed to launch BLACK: {exc}")

        try:
            white_proc = BotProcess(
                white_cfg.build_command(opening_arg),
                expect_debug=white_cfg.expects_debug,
            )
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


@dataclass
class MatchReport:
    bot_a: BotMatchSummary
    bot_b: BotMatchSummary
    games: list[GameRecord]
    reason_counts: dict[str, int]
    warn_ms: int
    time_limit_ms: int
    opening_mode: str


def aggregate_match(
    bot_a_name: str,
    bot_b_name: str,
    games: list[GameRecord],
    warn_ms: int = 1800,
    time_limit_ms: int = 2000,
    opening_mode: str = "none",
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

    return MatchReport(
        bot_a=summaries["A"],
        bot_b=summaries["B"],
        games=games,
        reason_counts=reason_counts,
        warn_ms=warn_ms,
        time_limit_ms=time_limit_ms,
        opening_mode=opening_mode,
    )


def build_match_schedule(
    num_games: Optional[int],
    swap: bool,
    opening_mode: str,
) -> list[tuple[bool, Optional[Opening]]]:
    """Return a list of (a_is_black, opening_or_none) tuples for the match."""
    schedule: list[tuple[bool, Optional[Opening]]] = []
    if opening_mode == "suite":
        total = (2 * len(OPENING_SUITE_10)) if num_games is None else num_games
        for idx in range(total):
            if swap:
                opening = OPENING_SUITE_10[(idx // 2) % len(OPENING_SUITE_10)]
                a_is_black = (idx % 2) == 0
            else:
                opening = OPENING_SUITE_10[idx % len(OPENING_SUITE_10)]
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
) -> MatchReport:
    """Execute a full match and return the aggregated MatchReport."""
    schedule = build_match_schedule(num_games, swap, opening_mode)
    games: list[GameRecord] = []

    if publisher is not None:
        publisher.publish(
            {
                "type": "start",
                "name_a": bot_a.display_name,
                "name_b": bot_b.display_name,
                "total_games": len(schedule),
                "time_limit_ms": time_limit_ms,
            }
        )

    for idx, (a_is_black, opening) in enumerate(schedule, start=1):
        rec = play_game(
            game_index=idx,
            bot_a=bot_a,
            bot_b=bot_b,
            a_is_black=a_is_black,
            time_limit_ms=time_limit_ms,
            opening=opening,
            on_event=publisher.publish if publisher is not None else None,
        )
        games.append(rec)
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
            print(
                f"Game {idx:02d}/{len(schedule):02d}{op_label}: "
                f"B={rec.black_name} vs W={rec.white_name} -> "
                f"{win_label} [{rec.reason}] ({len(rec.moves)} moves)",
                flush=True,
            )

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
    )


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
    parser.add_argument("--name-a", default="", help="Display name for Bot A")
    parser.add_argument("--name-b", default="", help="Display name for Bot B")
    parser.add_argument(
        "--games",
        type=int,
        default=None,
        help="Number of games (default: 2, or 20 with --opening-suite)",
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
        choices=("none", "suite"),
        default=None,
        help="Opening mode: 'none' (empty board) or 'suite' (OPENING_SUITE_10)",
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
    ns = parser.parse_args(argv)

    if ns.opening_mode is not None:
        opening_mode = ns.opening_mode
    elif ns.opening_suite:
        opening_mode = "suite"
    else:
        opening_mode = "none"

    if ns.games is not None and ns.games <= 0:
        parser.error("--games must be a positive integer")
    if ns.time_limit_ms < 0:
        parser.error("--time-limit-ms must be >= 0")

    bot_a = BotConfig(
        executable=ns.bot_a,
        args=tuple(split_cli_args(ns.args_a)),
        name=ns.name_a or "BotA",
    )
    bot_b = BotConfig(
        executable=ns.bot_b,
        args=tuple(split_cli_args(ns.args_b)),
        name=ns.name_b or "BotB",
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
    )

    print(format_text_summary(report))
    if ns.markdown:
        print()
        print(format_markdown_summary(report))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
