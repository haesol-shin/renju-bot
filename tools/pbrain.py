"""Gomocup/piskvork `pbrain` protocol adapter for tools/arena.py.

`PbrainProcess` exposes the same interface as `arena.BotProcess` (the arena speaks the
course protocol: role line `0`/`1`, then `PLAYER, r, c` lines, bot answers `COMP, r, c`)
but talks to an external pbrain engine (e.g. Rapfi, Yixin) using
START / INFO / BEGIN / TURN / BOARD / END.

Coordinates: pbrain `x,y` are 0-based with x = column, y = row  ->  r = y, c = x.
Rule: `INFO rule 4` = Renju (the engine enforces black's forbidden moves itself; the
arena referee still validates every move).

Put external engines under tools/engines/ (git-ignored) and run e.g.
    python tools/arena.py --bot-a build/release/omok_bot.exe --bot-b tools/engines/rapfi/pbrain-rapfi-windows-avx2.exe --protocol-b pbrain --games 2 --opening-mode none
"""

from __future__ import annotations

import re
import time
from typing import Optional

try:
    from tools.arena import REASON_CRASH, REASON_INVALID_MOVE, REASON_TIMEOUT, BotProcess, ReadMoveResult
except ImportError:  # pragma: no cover - script-style execution
    from arena import (  # type: ignore[no-redef]
        REASON_CRASH,
        REASON_INVALID_MOVE,
        REASON_TIMEOUT,
        BotProcess,
        ReadMoveResult,
    )

BOARD_SIZE = 15
RULE_RENJU = 4

_XY_RE = re.compile(r"^\s*(-?\d+)\s*,\s*(-?\d+)\s*$")
_PLAYER_RE = re.compile(r"^\s*PLAYER\s*,\s*(-?\d+)\s*,\s*(-?\d+)\s*$", re.IGNORECASE)
# Informational output that is never a move.
_IGNORED_PREFIXES = ("MESSAGE", "DEBUG", "UNKNOWN", "OK")


def rc_to_xy(r: int, c: int) -> tuple[int, int]:
    return (c, r)


def xy_to_rc(x: int, y: int) -> tuple[int, int]:
    return (y, x)


def parse_pbrain_move(line: str) -> Optional[tuple[int, int]]:
    """Parse an engine reply `x,y` and return (r, c), or None if the line is not a move."""
    m = _XY_RE.match(line)
    if not m:
        return None
    return xy_to_rc(int(m.group(1)), int(m.group(2)))


def parse_opening_arg(opening_arg: Optional[str]) -> list[tuple[int, int]]:
    """Parse the arena's `r,c;r,c;...` opening string."""
    if not opening_arg:
        return []
    moves: list[tuple[int, int]] = []
    for part in opening_arg.split(";"):
        part = part.strip()
        if not part:
            continue
        r_s, c_s = part.split(",")
        moves.append((int(r_s), int(c_s)))
    return moves


class PbrainProcess(BotProcess):
    """Drive a pbrain engine with the arena's role/PLAYER line protocol."""

    def __init__(
        self,
        command: list[str],
        opening_moves: Optional[list[tuple[int, int]]] = None,
        timeout_turn_ms: int = 1650,
        timeout_match_ms: int = 100_000_000,
        rule: int = RULE_RENJU,
    ) -> None:
        super().__init__(command, expect_debug=False)
        self.moves: list[tuple[int, int]] = list(opening_moves or [])
        self.timeout_turn_ms = timeout_turn_ms
        self.timeout_match_ms = timeout_match_ms
        self.rule = rule
        self.color_index: Optional[int] = None  # 0 = black (moves on even plies), 1 = white
        self._started = False
        self._told_position = False

    # -- protocol helpers -------------------------------------------------

    def _start(self) -> bool:
        ok = self._raw(f"START {BOARD_SIZE}")
        for line in (
            f"INFO timeout_turn {self.timeout_turn_ms}",
            f"INFO timeout_match {self.timeout_match_ms}",
            f"INFO time_left {self.timeout_match_ms}",
            "INFO max_memory 0",
            "INFO game_type 1",
            f"INFO rule {self.rule}",
        ):
            ok = self._raw(line) and ok
        self._started = True
        return ok

    def _my_turn(self) -> bool:
        if self.color_index is None:
            return False
        return len(self.moves) % 2 == self.color_index

    def _prompt_move(self) -> bool:
        """Tell the engine the position and ask it to move."""
        if not self._started and not self._start():
            return False
        if not self._told_position:
            self._told_position = True
            if not self.moves:
                return self._raw("BEGIN")
            own = self.color_index if self.color_index is not None else len(self.moves) % 2
            ok = self._raw("BOARD")
            for i, (r, c) in enumerate(self.moves):
                x, y = rc_to_xy(r, c)
                field = 1 if (i % 2) == own else 2
                ok = self._raw(f"{x},{y},{field}") and ok
            return self._raw("DONE") and ok
        x, y = rc_to_xy(*self.moves[-1])
        return self._raw(f"TURN {x},{y}")

    # -- BotProcess interface --------------------------------------------

    def _raw(self, line: str) -> bool:
        """Send one raw pbrain command."""
        return BotProcess.send_line(self, line)

    def send_line(self, line: str) -> bool:
        """Arena entry point: consume a `0`/`1` role line or `PLAYER, r, c`."""
        text = line.strip()
        if text in ("0", "1"):
            self.color_index = int(text)
            if self._my_turn():
                return self._prompt_move()
            return True
        m = _PLAYER_RE.match(text)
        if m:
            self.moves.append((int(m.group(1)), int(m.group(2))))
            return self._prompt_move()
        return True

    def read_move(self, time_limit_ms: int) -> ReadMoveResult:
        t_start = time.perf_counter()
        deadline = None if time_limit_ms <= 0 else t_start + time_limit_ms / 1000.0
        while True:
            remaining = None
            if deadline is not None:
                remaining = deadline - time.perf_counter()
                if remaining <= 0:
                    return ReadMoveResult(
                        REASON_TIMEOUT,
                        (time.perf_counter() - t_start) * 1000.0,
                        detail=f"Exceeded {time_limit_ms}ms wall-clock limit",
                    )
            try:
                item = self._stdout_q.get(timeout=remaining)
            except Exception:
                return ReadMoveResult(
                    REASON_TIMEOUT,
                    (time.perf_counter() - t_start) * 1000.0,
                    detail=f"Exceeded {time_limit_ms}ms wall-clock limit",
                )
            if item is None:
                tail = self.recent_stderr_summary()
                detail = f"EOF before move (exit={self.proc.poll()})"
                if tail:
                    detail += f"; stderr: {tail}"
                return ReadMoveResult(
                    REASON_CRASH, (time.perf_counter() - t_start) * 1000.0, detail=detail
                )
            t_recv, raw = item
            elapsed_ms = (t_recv - t_start) * 1000.0
            if time_limit_ms > 0 and elapsed_ms > time_limit_ms:
                return ReadMoveResult(
                    REASON_TIMEOUT,
                    elapsed_ms,
                    raw_line=raw.strip(),
                    detail=f"Move arrived at {elapsed_ms:.1f}ms > {time_limit_ms}ms limit",
                )
            text = raw.strip()
            if not text or text.upper().startswith(_IGNORED_PREFIXES):
                continue
            move = parse_pbrain_move(text)
            if move is None:
                if text.upper().startswith("ERROR"):
                    continue  # e.g. unsupported INFO key; a missing move times out instead
                return ReadMoveResult(
                    REASON_INVALID_MOVE,
                    elapsed_ms,
                    raw_line=text,
                    detail=f"Invalid pbrain output: {text!r}",
                )
            self.moves.append(move)
            return ReadMoveResult("OK", elapsed_ms, move=move, raw_line=text)

    def close(self) -> None:
        if not self._closed and self._started:
            self._raw("END")
        super().close()
