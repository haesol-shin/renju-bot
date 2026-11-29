"""Live experiment feed: validates and aggregates arena events for web spectating.

Tools-only (never part of the submission). Standard library only.
"""

from __future__ import annotations

import math
import re
import threading
import time
from typing import Any, Optional

BOARD_SIZE = 15
MAX_EXPERIMENTS = 20
MAX_GAMES = 500
MAX_MOVES = 300
MAX_TEXT = 64
_ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,32}$")
_COLORS = ("BLACK", "WHITE")


class EventError(ValueError):
    """Raised when a published event fails validation."""


def _is_int(v: Any) -> bool:
    return isinstance(v, int) and not isinstance(v, bool)


def _text(v: Any, field: str, *, allow_none: bool = False) -> Optional[str]:
    if v is None and allow_none:
        return None
    if not isinstance(v, str):
        raise EventError(f"{field} must be a string.")
    return v[:MAX_TEXT]


def _int(v: Any, field: str, lo: int, hi: int) -> int:
    if not _is_int(v) or v < lo or v > hi:
        raise EventError(f"{field} must be an integer in [{lo}, {hi}].")
    return v


def _cell(v: Any, field: str) -> int:
    return _int(v, field, 0, BOARD_SIZE - 1)


def valid_experiment_id(exp_id: str) -> bool:
    return bool(_ID_RE.match(exp_id or ""))


class ExperimentRegistry:
    """Thread-safe in-memory store of live/finished arena experiments."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._items: dict[str, dict[str, Any]] = {}

    # -- queries -----------------------------------------------------------
    def list(self) -> list[dict[str, Any]]:
        with self._lock:
            return [
                {
                    "id": e["id"],
                    "name_a": e["name_a"],
                    "name_b": e["name_b"],
                    "status": e["status"],
                    "games_done": e["games_done"],
                    "total_games": e["total_games"],
                    "updated_at": e["updated_at"],
                }
                for e in self._items.values()
            ]

    def get(self, exp_id: str) -> Optional[dict[str, Any]]:
        with self._lock:
            e = self._items.get(exp_id)
            if e is None:
                return None
            return {**e, "games": [{**g, "moves": list(g["moves"])} for g in e["games"]]}

    # -- ingestion ---------------------------------------------------------
    def publish(self, exp_id: str, event: Any) -> dict[str, Any]:
        """Validate and apply one event. Raises EventError on invalid input."""
        if not valid_experiment_id(exp_id):
            raise EventError("Invalid experiment id.")
        if not isinstance(event, dict):
            raise EventError("Event must be an object.")
        kind = event.get("type")
        if not isinstance(kind, str):
            raise EventError("Event type is required.")

        with self._lock:
            if kind == "start":
                return self._start(exp_id, event)
            exp = self._items.get(exp_id)
            if exp is None:
                raise EventError("Unknown experiment; send 'start' first.")
            if kind == "game_start":
                self._game_start(exp, event)
            elif kind == "move":
                self._move(exp, event)
            elif kind == "game_end":
                self._game_end(exp, event)
            elif kind == "end":
                exp["status"] = "finished"
            else:
                raise EventError(f"Unknown event type {kind!r}.")
            exp["updated_at"] = time.time()
            return {"ok": True}

    def _start(self, exp_id: str, ev: dict[str, Any]) -> dict[str, Any]:
        name_a = _text(ev.get("name_a"), "name_a")
        name_b = _text(ev.get("name_b"), "name_b")
        total = _int(ev.get("total_games"), "total_games", 1, MAX_GAMES)
        limit = _int(ev.get("time_limit_ms", 2000), "time_limit_ms", 0, 600000)
        if exp_id not in self._items and len(self._items) >= MAX_EXPERIMENTS:
            finished = [k for k, v in self._items.items() if v["status"] == "finished"]
            if not finished:
                raise EventError("Too many running experiments.")
            oldest = min(finished, key=lambda k: self._items[k]["updated_at"])
            del self._items[oldest]
        self._items[exp_id] = {
            "id": exp_id,
            "name_a": name_a,
            "name_b": name_b,
            "total_games": total,
            "time_limit_ms": limit,
            "status": "running",
            "games_done": 0,
            "wins": {},
            "draws": 0,
            "max_time_ms": 0.0,
            "games": [],
            "updated_at": time.time(),
        }
        return {"ok": True}

    @staticmethod
    def _find_game(exp: dict[str, Any], idx: int) -> dict[str, Any]:
        for g in reversed(exp["games"]):
            if g["index"] == idx:
                return g
        raise EventError(f"Unknown game_index {idx}.")

    def _game_start(self, exp: dict[str, Any], ev: dict[str, Any]) -> None:
        if len(exp["games"]) >= MAX_GAMES:
            raise EventError("Too many games.")
        raw_open = ev.get("opening_moves") or []
        if not isinstance(raw_open, list) or len(raw_open) > 10:
            raise EventError("opening_moves must be a short list.")
        opening = []
        for pt in raw_open:
            if not isinstance(pt, (list, tuple)) or len(pt) != 2:
                raise EventError("Invalid opening move.")
            opening.append([_cell(pt[0], "row"), _cell(pt[1], "col")])
        exp["games"].append(
            {
                "index": _int(ev.get("game_index"), "game_index", 1, MAX_GAMES),
                "black_name": _text(ev.get("black_name"), "black_name"),
                "white_name": _text(ev.get("white_name"), "white_name"),
                "opening_name": _text(ev.get("opening_name"), "opening_name", allow_none=True),
                "moves": [],
                "finished": False,
                "winner_name": None,
                "reason": None,
            }
        )
        exp["current_game"] = exp["games"][-1]["index"]

    def _move(self, exp: dict[str, Any], ev: dict[str, Any]) -> None:
        game = self._find_game(exp, _int(ev.get("game_index"), "game_index", 1, MAX_GAMES))
        if len(game["moves"]) >= MAX_MOVES:
            raise EventError("Too many moves.")
        color = ev.get("color")
        if color not in _COLORS:
            raise EventError("color must be BLACK or WHITE.")
        t = ev.get("time_ms", 0)
        if isinstance(t, bool) or not isinstance(t, (int, float)) or not math.isfinite(t) or t < 0:
            raise EventError("time_ms must be a finite non-negative number.")
        t = min(float(t), 3_600_000.0)
        row, col = ev.get("row"), ev.get("col")
        # (-1, -1) marks a timeout turn (no stone placed).
        if not (row == -1 and col == -1 and _is_int(row) and _is_int(col)):
            row, col = _cell(row, "row"), _cell(col, "col")
        game["moves"].append(
            {
                "turn": _int(ev.get("turn"), "turn", 1, MAX_MOVES),
                "row": row,
                "col": col,
                "color": color,
                "time_ms": t,
                "opening": bool(ev.get("opening", False)),
            }
        )
        if not ev.get("opening", False):
            exp["max_time_ms"] = max(exp["max_time_ms"], t)

    def _game_end(self, exp: dict[str, Any], ev: dict[str, Any]) -> None:
        game = self._find_game(exp, _int(ev.get("game_index"), "game_index", 1, MAX_GAMES))
        if game["finished"]:
            return
        winner = _text(ev.get("winner_name"), "winner_name", allow_none=True)
        game["finished"] = True
        game["winner_name"] = winner
        game["reason"] = _text(ev.get("reason"), "reason")
        exp["games_done"] += 1
        if winner is None:
            exp["draws"] += 1
        else:
            exp["wins"][winner] = exp["wins"].get(winner, 0) + 1
