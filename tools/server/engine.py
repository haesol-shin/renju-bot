"""Match room state machine and referee engine for local, human, and remote Omok matches.

Pure Python 3.12 standard library, cleanly reusing tools/renju_referee.py and tools/arena.py.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import json
import math
import os
from pathlib import Path
import random
import re
import secrets
import sys
import threading
import time
from typing import Any, Callable, Iterable, Optional, Sequence
import urllib.parse
import uuid

# Support both `python -m tools.server.app` and `python tools/server/app.py`
_TOOLS_DIR = Path(__file__).resolve().parent.parent
_REPO_ROOT = _TOOLS_DIR.parent
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tools.bridge import RemoteBridge, STATUS_LABELS

from tools.arena import (
    ALL_END_REASONS,
    REASON_CRASH,
    REASON_DRAW,
    REASON_FIVE_IN_A_ROW,
    REASON_FORBIDDEN_BLACK,
    REASON_INVALID_MOVE,
    REASON_TIMEOUT,
    BotConfig,
    BotMatchSummary,
    BotProcess,
    GameRecord,
    MatchReport,
    TurnRecord,
    aggregate_match,
    build_match_schedule,
    detect_blunders,
    format_markdown_summary,
    split_cli_args,
)
from tools.ladder import (
    interpolate_elo_for_strength,
    interpolate_strength_for_elo,
    select_equal_spaced_levels,
)
from tools.renju_referee import (
    BOARD_SIZE,
    OPENING_SUITE_10,
    MoveOutcome,
    Opening,
    RenjuBoard,
    Stone,
    in_bounds,
)


ROOM_CODE_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
KNOWN_STRATEGIES: tuple[str, ...] = ("best", "greedy", "alphabeta", "id_tt", "vcf")

ALLOWED_LOCAL_BOT_BOOL_FLAGS: frozenset[str] = frozenset({"--debug", "--show-board", "--no-book", "--no-ponder"})
ALLOWED_LOCAL_BOT_VALUE_FLAGS: frozenset[str] = frozenset(
    {"--strategy", "--level", "--strength", "--seed", "--nodes", "--time-ms", "--soft-time-ms", "--tt-mb", "--threads"}
)
_SAFE_STRATEGY_RE = re.compile(r"^[A-Za-z0-9_.-]{1,64}$")

DEFAULT_LADDER_POINTS: tuple[dict[str, Any], ...] = (
    {"strength": 0, "elo": 0.0},
    {"strength": 10, "elo": 147.2},
    {"strength": 20, "elo": 182.1},
    {"strength": 30, "elo": 329.2},
    {"strength": 40, "elo": 476.4},
    {"strength": 50, "elo": 546.9},
    {"strength": 60, "elo": 737.7},
    {"strength": 70, "elo": 952.6},
    {"strength": 80, "elo": 987.4},
    {"strength": 90, "elo": 1057.9},
    {"strength": 100, "elo": 1439.6},
)
LADDER_RATING_NOTE = "우리 엔진 기준 상대 Elo (s=0 기준 0, 사람 레이팅과 다를 수 있음)"


def load_ladder_data(repo_root: Optional[Path] = None) -> dict[str, Any]:
    """Load strength->Elo calibration from tools/ladder_ratings.json with safe fallback."""
    candidates: list[Path] = []
    if repo_root is not None:
        candidates.append(repo_root / "tools" / "ladder_ratings.json")
    candidates.append(_TOOLS_DIR / "ladder_ratings.json")
    candidates.append((repo_root or _REPO_ROOT) / "tools" / "out" / "ladder.json")

    points: list[dict[str, Any]] = [dict(p) for p in DEFAULT_LADDER_POINTS]
    source = "builtin"
    for ladder_path in candidates:
        if not ladder_path.is_file():
            continue
        try:
            raw = json.loads(ladder_path.read_text(encoding="utf-8"))
            raw_pts = raw.get("points") if isinstance(raw, dict) else None
            if isinstance(raw_pts, list) and len(raw_pts) >= 2:
                parsed_pts: list[dict[str, Any]] = []
                for item in raw_pts:
                    if isinstance(item, dict) and "strength" in item and "elo" in item:
                        parsed_pts.append(
                            {
                                "strength": max(0, min(100, int(item["strength"]))),
                                "elo": round(float(item["elo"]), 1),
                            }
                        )
                if len(parsed_pts) >= 2:
                    points = parsed_pts
                    source = ladder_path.name
                    break
        except (OSError, ValueError, TypeError):
            continue

    levels = select_equal_spaced_levels(points, count=5)
    min_elo = interpolate_elo_for_strength(points, 0)
    max_elo = interpolate_elo_for_strength(points, 100)
    return {
        "source": source,
        "points": points,
        "levels": levels,
        "min_elo": min_elo,
        "max_elo": max_elo,
        "note": LADDER_RATING_NOTE,
    }

_METRICS_INT_FIELDS: tuple[str, ...] = ("turn", "depth", "nodes", "candidates")
_METRICS_FLOAT_FIELDS: tuple[str, ...] = ("time_ms", "nps", "score", "tt_hit_rate")
_METRICS_BOOL_FIELDS: tuple[str, ...] = ("vcf",)
_MAX_PV_LEN = 16
SLOT_LEASE_S = 45.0  # a remote slot with no poll/move for this long is considered gone
DEFAULT_ROOM_IDLE_TIMEOUT_S = 1800.0  # expire inactive rooms after 30 minutes
MAX_ROUNDS = 20
_MAX_TOP_MOVES_LEN = 10


def _is_strict_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _is_finite_number(value: Any) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def parse_strict_int(
    value: Any,
    field_name: str,
    *,
    min_value: Optional[int] = None,
    max_value: Optional[int] = None,
) -> int:
    """Parse an integer while rejecting booleans, floats, and invalid values."""
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be an integer, not boolean.")
    if isinstance(value, int):
        parsed = value
    elif isinstance(value, str):
        text = value.strip()
        if not text:
            raise ValueError(f"{field_name} must be an integer.")
        try:
            parsed = int(text)
        except ValueError as exc:
            raise ValueError(f"Invalid integer for {field_name}.") from exc
    else:
        raise ValueError(f"{field_name} must be an integer.")

    if min_value is not None and parsed < min_value:
        raise ValueError(f"{field_name} must be >= {min_value}.")
    if max_value is not None and parsed > max_value:
        raise ValueError(f"{field_name} must be <= {max_value}.")
    return parsed


def parse_non_negative_float(value: Any, field_name: str) -> float:
    """Parse a finite non-negative float while rejecting booleans, NaN, and Inf."""
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be a number, not boolean.")
    try:
        parsed = float(value)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"Invalid numeric value for {field_name}.") from exc
    if not math.isfinite(parsed) or parsed < 0.0:
        raise ValueError(f"{field_name} must be a finite non-negative number.")
    return parsed


def sanitize_metrics(raw: Any) -> Optional[dict[str, Any]]:
    """Strictly sanitize untrusted remote search metrics."""
    if not isinstance(raw, dict):
        return None

    clean: dict[str, Any] = {}
    for key in _METRICS_INT_FIELDS:
        val = raw.get(key)
        if _is_strict_int(val):
            clean[key] = val

    for key in _METRICS_FLOAT_FIELDS:
        val = raw.get(key)
        if _is_finite_number(val):
            clean[key] = val

    for key in _METRICS_BOOL_FIELDS:
        val = raw.get(key)
        if isinstance(val, bool):
            clean[key] = val

    raw_pv = raw.get("pv")
    if isinstance(raw_pv, list):
        clean_pv: list[list[int]] = []
        for pt in raw_pv:
            if len(clean_pv) >= _MAX_PV_LEN:
                break
            if isinstance(pt, (list, tuple)) and len(pt) == 2:
                r, c = pt[0], pt[1]
                if _is_strict_int(r) and _is_strict_int(c) and in_bounds(r, c):
                    clean_pv.append([r, c])
        clean["pv"] = clean_pv

    raw_top = raw.get("top_moves")
    if isinstance(raw_top, list):
        clean_top: list[list[int | float]] = []
        for item in raw_top:
            if len(clean_top) >= _MAX_TOP_MOVES_LEN:
                break
            if isinstance(item, (list, tuple)) and len(item) == 3:
                r, c, sc = item[0], item[1], item[2]
                if (
                    _is_strict_int(r)
                    and _is_strict_int(c)
                    and in_bounds(r, c)
                    and _is_finite_number(sc)
                ):
                    clean_top.append([r, c, sc])
        clean["top_moves"] = clean_top

    return clean if clean else None


def resolve_executable_realpath(
    executable: str,
    repo_root: Optional[Path] = None,
) -> Optional[tuple[str, str]]:
    """Resolve `executable` to (normcase_key, realpath) if it points to an existing file."""
    raw = (executable or "").strip()
    if not raw:
        return None
    p = Path(raw)
    if not p.is_absolute() and repo_root is not None:
        cand = repo_root / p
        if cand.is_file():
            p = cand
    try:
        real = os.path.realpath(str(p.resolve()))
    except OSError:
        return None
    if not Path(real).is_file():
        return None
    return os.path.normcase(real), real


def validate_local_bot_args(args: Sequence[str]) -> tuple[bool, str]:
    """Validate that local bot CLI arguments contain only safe, known flags."""
    i = 0
    n = len(args)
    while i < n:
        tok = str(args[i])
        if tok in ALLOWED_LOCAL_BOT_BOOL_FLAGS:
            i += 1
            continue

        flag: Optional[str] = None
        val: Optional[str] = None
        if tok in ALLOWED_LOCAL_BOT_VALUE_FLAGS:
            if i + 1 >= n:
                return False, f"Missing value for CLI flag {tok!r}."
            flag = tok
            val = str(args[i + 1])
            i += 2
        elif "=" in tok:
            left, right = tok.split("=", 1)
            if left in ALLOWED_LOCAL_BOT_VALUE_FLAGS:
                flag = left
                val = right
                i += 1

        if flag is None or val is None:
            return False, f"Disallowed local bot CLI argument: {tok!r}."

        if flag == "--strategy":
            if not _SAFE_STRATEGY_RE.match(val):
                return False, f"Invalid --strategy value: {val!r}."
        else:
            try:
                num = int(val)
            except ValueError:
                return False, f"Flag {flag} requires an integer value, got {val!r}."
            if flag == "--tt-mb":
                if not (1 <= num <= 4096):
                    return False, "Flag --tt-mb must be between 1 and 4096."
            elif flag == "--level":
                if not (1 <= num <= 5):
                    return False, "Flag --level must be between 1 and 5."
            elif flag == "--strength":
                if not (0 <= num <= 100):
                    return False, "Flag --strength must be between 0 and 100."
            elif flag == "--seed":
                if not (0 <= num <= (1 << 64) - 1):
                    return False, "Flag --seed must be a non-negative 64-bit integer."
            elif flag == "--nodes":
                if not (0 <= num <= 1000000000):
                    return False, "Flag --nodes must be between 0 and 1000000000."
            elif flag == "--threads":
                if not (1 <= num <= 64):
                    return False, "Flag --threads must be between 1 and 64."
            else:
                if not (0 <= num <= 600000):
                    return False, f"Flag {flag} must be between 0 and 600000."

    return True, ""


def discover_local_bots(repo_root: Optional[Path] = None) -> dict[str, Any]:
    """Auto-discover local C++ bot executables and known strategies."""
    root = repo_root or _REPO_ROOT
    candidates = [
        ("Release (build/release/omok_bot.exe)", root / "build" / "release" / "omok_bot.exe"),
        ("Release (build/Release/omok_bot.exe)", root / "build" / "Release" / "omok_bot.exe"),
        ("EXP (build/exp004/omok_bot.exe)", root / "build" / "exp004" / "omok_bot.exe"),
        ("Debug (build/debug/omok_bot.exe)", root / "build" / "debug" / "omok_bot.exe"),
        ("Debug (build/Debug/omok_bot.exe)", root / "build" / "Debug" / "omok_bot.exe"),
        ("Release (build/release/omok_bot)", root / "build" / "release" / "omok_bot"),
        ("Debug (build/debug/omok_bot)", root / "build" / "debug" / "omok_bot"),
        ("Build (build/omok_bot.exe)", root / "build" / "omok_bot.exe"),
        ("omok_bot.exe", root / "omok_bot.exe"),
    ]
    # Also auto-discover any custom .exe bots placed directly in root or root/bots/
    for extra_dir, prefix in ((root, ""), (root / "bots", "bots/")):
        if extra_dir.is_dir():
            for p in sorted(extra_dir.glob("*.exe")):
                candidates.append((f"{prefix}{p.name}", p))
    seen_paths: set[str] = set()
    executables: list[dict[str, Any]] = []
    for label, path in candidates:
        resolved = str(path.resolve())
        norm_key = resolved.lower()
        if norm_key in seen_paths:
            continue
        if path.is_file():
            seen_paths.add(norm_key)
            executables.append(
                {
                    "label": label,
                    "path": str(path),
                    "exists": True,
                }
            )

    return {
        "executables": executables,
        "strategies": list(KNOWN_STRATEGIES),
        "ladder": load_ladder_data(root),
        "openings": [
            {
                "name": op.name,
                "moves": [[r, c] for r, c in op.moves],
                "arg": op.to_cli_arg(),
            }
            for op in OPENING_SUITE_10
        ],
    }


def parse_bot_config(raw: Optional[dict[str, Any]], default_name: str) -> Optional[BotConfig]:
    """Construct an arena BotConfig from API JSON payload."""
    if not raw or not isinstance(raw, dict):
        return None
    executable = str(raw.get("executable") or "").strip()
    if not executable:
        return None

    extra_args = raw.get("args", "")
    if isinstance(extra_args, list):
        args_list = [str(x) for x in extra_args if str(x).strip()]
    else:
        try:
            args_list = split_cli_args(str(extra_args or ""))
        except ValueError as exc:
            raise ValueError(f"Malformed bot CLI args: {exc}") from exc

    strategy = str(raw.get("strategy") or "").strip()
    display_tag = ""
    if strategy.lower().startswith("level:"):
        lvl_str = strategy.split(":", 1)[1].strip()
        if lvl_str in ("1", "2", "3", "4", "5") and "--level" not in args_list:
            args_list = ["--level", lvl_str, *args_list]
            display_tag = f"Lv.{lvl_str}"
    elif strategy.lower().startswith("strength:"):
        s_str = strategy.split(":", 1)[1].strip()
        try:
            s_val = int(s_str)
        except ValueError as exc:
            raise ValueError(f"Invalid strength strategy: {strategy!r}") from exc
        if not (0 <= s_val <= 100):
            raise ValueError("Strength must be between 0 and 100.")
        if "--strength" not in args_list:
            args_list = ["--strength", str(s_val), *args_list]
            display_tag = f"S{s_val}"
    elif strategy.lower().startswith("rating:"):
        r_str = strategy.split(":", 1)[1].strip()
        try:
            r_val = float(r_str)
        except ValueError as exc:
            raise ValueError(f"Invalid rating strategy: {strategy!r}") from exc
        ladder = load_ladder_data()
        s_val = interpolate_strength_for_elo(ladder["points"], r_val)
        if "--strength" not in args_list:
            args_list = ["--strength", str(s_val), *args_list]
            display_tag = f"봇 레이팅 {int(round(r_val))}"
    elif strategy and strategy.lower() not in ("none", "custom") and "--strategy" not in args_list:
        args_list.extend(["--strategy", strategy])
        display_tag = strategy

    if raw.get("debug") and "--debug" not in args_list:
        args_list.append("--debug")

    name = str(raw.get("name") or "").strip()
    if not name:
        stem = Path(executable).stem or default_name
        name = f"{stem} ({display_tag})" if display_tag else stem

    return BotConfig(executable=executable, args=tuple(args_list), name=name)


def _summary_bot_to_dict(s: BotMatchSummary) -> dict[str, Any]:
    return {
        "side": s.side,
        "name": s.name,
        "games": s.games,
        "wins": s.wins,
        "losses": s.losses,
        "draws": s.draws,
        "win_rate": round(s.win_rate, 1),
        "score_rate": round(s.score_rate, 1),
        "black_games": s.black_games,
        "black_wins": s.black_wins,
        "black_losses": s.black_losses,
        "black_draws": s.black_draws,
        "black_win_rate": round(s.black_win_rate, 1),
        "white_games": s.white_games,
        "white_wins": s.white_wins,
        "white_losses": s.white_losses,
        "white_draws": s.white_draws,
        "white_win_rate": round(s.white_win_rate, 1),
        "avg_time_ms": round(s.avg_time_ms, 1),
        "max_time_ms": round(s.max_time_ms, 1),
        "warn_turns": s.warn_turns,
        "timeouts": s.timeouts,
        "forbidden_losses": s.forbidden_losses,
        "crashes": s.crashes,
        "invalid_moves": s.invalid_moves,
        "avg_depth": round(s.avg_depth, 2) if s.avg_depth is not None else None,
        "avg_candidates": round(s.avg_candidates, 1) if s.avg_candidates is not None else None,
        "avg_nps": round(s.avg_nps, 0) if s.avg_nps is not None else None,
    }


def _report_to_dict(report: MatchReport) -> dict[str, Any]:
    return {
        "total_games": len(report.games),
        "warn_ms": report.warn_ms,
        "time_limit_ms": report.time_limit_ms,
        "opening_mode": report.opening_mode,
        "bot_a": _summary_bot_to_dict(report.bot_a),
        "bot_b": _summary_bot_to_dict(report.bot_b),
        "reason_counts": {r: report.reason_counts.get(r, 0) for r in ALL_END_REASONS},
        "markdown": format_markdown_summary(report),
    }


@dataclass
class SlotInfo:
    slot: str  # "A" or "B"
    kind: str  # "human", "local", "remote"
    name: str
    connected: bool = False
    token: str = ""
    last_seen: float = 0.0
    bot_config: Optional[BotConfig] = None

    def to_dict(self, color_now: Optional[str] = None) -> dict[str, Any]:
        return {
            "slot": self.slot,
            "kind": self.kind,
            "name": self.name,
            "connected": self.connected,
            "last_seen": round(self.last_seen, 2) if self.last_seen else None,
            "color_now": color_now,
        }


@dataclass
class ActiveGameState:
    game_index: int
    black_side: str
    white_side: str
    black_name: str
    white_name: str
    opening_name: Optional[str] = None
    opening_moves: list[list[int]] = field(default_factory=list)
    board: RenjuBoard = field(default_factory=RenjuBoard)
    moves: list[TurnRecord] = field(default_factory=list)
    status: str = "ongoing"  # "ongoing" | "finished"
    winner: Optional[str] = None
    winner_color: Optional[str] = None
    winner_name: Optional[str] = None
    reason: str = ""
    detail: str = ""

    def to_game_record(self) -> GameRecord:
        return GameRecord(
            game_index=self.game_index,
            black_side=self.black_side,
            white_side=self.white_side,
            black_name=self.black_name,
            white_name=self.white_name,
            opening_name=self.opening_name,
            opening_moves=[list(m) for m in self.opening_moves],
            winner=self.winner,
            winner_color=self.winner_color,
            winner_name=self.winner_name,
            reason=self.reason or REASON_DRAW,
            detail=self.detail,
            moves=list(self.moves),
            blunder_turns=detect_blunders(self.moves),
        )

    def to_snapshot(self) -> dict[str, Any]:
        fmap = self.board.list_forbidden_map()
        forbidden_points = [[r, c] for (r, c) in sorted(fmap.keys())]
        forbidden_map = {f"{r},{c}": ftype.value for (r, c), ftype in fmap.items()}
        return {
            "game_index": self.game_index,
            "opening_name": self.opening_name,
            "opening_moves": self.opening_moves,
            "black_side": self.black_side,
            "white_side": self.white_side,
            "black_name": self.black_name,
            "white_name": self.white_name,
            "next_stone": self.board.next_stone.label,
            "board": [row[:] for row in self.board.grid],
            "forbidden_points": forbidden_points,
            "forbidden_map": forbidden_map,
            "moves": [m.to_dict() for m in self.moves],
            "blunder_turns": detect_blunders(self.moves),
            "status": self.status,
            "winner": self.winner,
            "winner_color": self.winner_color,
            "winner_name": self.winner_name,
            "reason": self.reason,
            "detail": self.detail,
        }


class MatchRoom:
    """Thread-safe state machine for a single match room."""

    def __init__(
        self,
        code: str,
        mode: str,
        games: int = 1,
        swap_colors: bool = True,
        opening_mode: str = "none",
        time_limit_ms: int = 2000,
        warn_ms: int = 1800,
        delay_ms: int = 0,
        human_color: str = "BLACK",
        bot_a: Optional[BotConfig] = None,
        bot_b: Optional[BotConfig] = None,
        initial_moves: Optional[list[tuple[int, int]]] = None,
        adaptive: bool = False,
        bot_strength: Optional[int] = None,
        bot_rating: Optional[int] = None,
        on_human_game_finished: Optional[Callable[[Optional[bool], int], None]] = None,
    ) -> None:
        self.code = code
        self.mode = mode
        self.total_games = max(1, min(100, int(games)))
        self.swap_colors = bool(swap_colors)
        self.opening_mode = "suite" if opening_mode == "suite" else "none"
        self.time_limit_ms = max(0, int(time_limit_ms))
        self.warn_ms = max(0, int(warn_ms))
        self.delay_ms = max(0, min(2000, int(delay_ms)))
        self.human_color = "WHITE" if str(human_color).upper() == "WHITE" else "BLACK"
        self.initial_moves: list[tuple[int, int]] = list(initial_moves or [])
        self.adaptive = bool(adaptive)
        self.bot_strength = bot_strength
        self.bot_rating = bot_rating
        self._on_human_game_finished = on_human_game_finished

        self.created_at = time.time()
        self.last_activity = time.monotonic()
        self.status = "waiting"  # waiting | running | finished | stopped | error
        self.error_message = ""
        self.bot_thinking = False
        self.seq = 1

        self._lock = threading.RLock()
        self._cond = threading.Condition(self._lock)
        self._stop_event = threading.Event()
        self._worker: Optional[threading.Thread] = None
        self._active_procs: set[BotProcess] = set()

        # Human vs Bot persistent process state
        self._human_bot_proc: Optional[BotProcess] = None
        self._human_bot_move_op_lock = threading.Lock()

        # Remote long-polling state
        self._slot_events: dict[str, list[dict[str, Any]]] = {"A": [], "B": []}
        self._slot_next_seq: dict[str, int] = {"A": 0, "B": 0}
        self.rounds: list[dict[str, Any]] = []
        self._round_config: Optional[dict[str, Any]] = None
        self._pending_turn_id: Optional[str] = None
        self._pending_turn_slot: Optional[str] = None
        self._pending_turn_result: Optional[dict[str, Any]] = None
        self._processed_turns: dict[str, dict[str, Any]] = {}

        # Configure slots
        if mode == "human_vs_bot":
            opponent_bot = bot_b or bot_a
            self.slots: dict[str, SlotInfo] = {
                "A": SlotInfo(slot="A", kind="human", name="Human", connected=True, last_seen=self.created_at),
                "B": SlotInfo(
                    slot="B",
                    kind="local",
                    name=opponent_bot.display_name if opponent_bot else "LocalBot",
                    connected=opponent_bot is not None,
                    last_seen=self.created_at if opponent_bot else 0.0,
                    bot_config=opponent_bot,
                ),
            }
        elif mode == "local_bot_vs_bot":
            self.slots = {
                "A": SlotInfo(
                    slot="A",
                    kind="local",
                    name=bot_a.display_name if bot_a else "BotA",
                    connected=bot_a is not None,
                    last_seen=self.created_at if bot_a else 0.0,
                    bot_config=bot_a,
                ),
                "B": SlotInfo(
                    slot="B",
                    kind="local",
                    name=bot_b.display_name if bot_b else "BotB",
                    connected=bot_b is not None,
                    last_seen=self.created_at if bot_b else 0.0,
                    bot_config=bot_b,
                ),
            }
        else:  # remote_bot_vs_bot
            self.slots = {
                "A": SlotInfo(slot="A", kind="remote", name="Waiting for Bot A...", connected=False),
                "B": SlotInfo(slot="B", kind="remote", name="Waiting for Bot B...", connected=False),
            }

        self.games: list[GameRecord] = []
        self.current_game: Optional[ActiveGameState] = None

        # Pre-initialize board view for human_vs_bot so initial position/forbidden points show immediately
        if mode == "human_vs_bot":
            self._init_human_game(game_index=1)

    def touch(self) -> None:
        self.last_activity = time.monotonic()

    def _bump_seq(self) -> None:
        self.seq += 1
        self.last_activity = time.monotonic()

    def _register_proc(self, proc: BotProcess) -> None:
        with self._lock:
            self._active_procs.add(proc)

    def _close_proc(self, proc: Optional[BotProcess]) -> None:
        if proc is None:
            return
        with self._lock:
            self._active_procs.discard(proc)
        proc.close()

    def _close_all_procs(self) -> None:
        with self._lock:
            procs = list(self._active_procs)
            self._active_procs.clear()
            hb = self._human_bot_proc
            self._human_bot_proc = None
        if hb is not None and hb not in procs:
            procs.append(hb)
        for p in procs:
            try:
                p.close()
            except Exception:
                pass

    def _push_remote_event(self, slot: str, payload: dict[str, Any]) -> dict[str, Any]:
        with self._cond:
            self._slot_next_seq[slot] += 1
            ev = dict(payload)
            ev["seq"] = self._slot_next_seq[slot]
            self._slot_events[slot].append(ev)
            self._cond.notify_all()
            return ev

    def _init_human_game(self, game_index: int) -> None:
        human_is_black = self.human_color == "BLACK"
        black_side, white_side = ("A", "B") if human_is_black else ("B", "A")
        black_name = self.slots[black_side].name
        white_name = self.slots[white_side].name

        board = RenjuBoard()
        turns: list[TurnRecord] = []
        opening_name: Optional[str] = None
        opening_moves_list: list[list[int]] = []

        if self.initial_moves:
            opening_name = f"Branched ({len(self.initial_moves)} plies)"
            opening_moves_list = [[r, c] for r, c in self.initial_moves]
            for idx, (r, c) in enumerate(self.initial_moves, start=1):
                mover_color = board.next_stone.label
                res = board.play(r, c)
                if res.outcome != MoveOutcome.ONGOING:
                    raise ValueError(f"Initial move ({r}, {c}) ended game: {res.reason}")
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
        elif self.opening_mode == "suite":
            op = OPENING_SUITE_10[(game_index - 1) % len(OPENING_SUITE_10)]
            opening_name = op.name
            opening_moves_list = [[r, c] for r, c in op.moves]
            for idx, (r, c) in enumerate(op.moves, start=1):
                mover_color = board.next_stone.label
                res = board.play(r, c)
                if res.outcome != MoveOutcome.ONGOING:
                    raise ValueError(f"Opening move ({r}, {c}) invalid: {res.reason}")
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

        self.current_game = ActiveGameState(
            game_index=game_index,
            black_side=black_side,
            white_side=white_side,
            black_name=black_name,
            white_name=white_name,
            opening_name=opening_name,
            opening_moves=opening_moves_list,
            board=board,
            moves=turns,
        )
        self._bump_seq()

    def _finalize_current_game(
        self,
        winner_stone: Optional[Stone],
        reason: str,
        detail: str = "",
    ) -> GameRecord:
        assert self.current_game is not None
        g = self.current_game
        g.status = "finished"
        g.reason = reason
        g.detail = detail
        if winner_stone == Stone.BLACK:
            g.winner = g.black_side
            g.winner_color = "BLACK"
            g.winner_name = g.black_name
        elif winner_stone == Stone.WHITE:
            g.winner = g.white_side
            g.winner_color = "WHITE"
            g.winner_name = g.white_name
        else:
            g.winner = None
            g.winner_color = None
            g.winner_name = None
        rec = g.to_game_record()
        self.games.append(rec)
        if self.mode == "human_vs_bot" and self.adaptive and self._on_human_game_finished is not None:
            human_won: Optional[bool] = None
            if g.winner == "A":
                human_won = True
            elif g.winner == "B":
                human_won = False
            self._on_human_game_finished(
                human_won,
                int(self.bot_strength) if self.bot_strength is not None else 50,
            )
        self._bump_seq()
        return rec

    def _compute_summary(self, names: Optional[tuple[str, str]] = None) -> dict[str, Any]:
        report = aggregate_match(
            bot_a_name=names[0] if names else self.slots["A"].name,
            bot_b_name=names[1] if names else self.slots["B"].name,
            games=list(self.games),
            warn_ms=self.warn_ms,
            time_limit_ms=self.time_limit_ms,
            opening_mode=self.opening_mode,
        )
        return _report_to_dict(report)

    def _slot_alive(self, slot: str) -> bool:
        info = self.slots[slot]
        return bool(info.connected and (time.time() - info.last_seen) < SLOT_LEASE_S)

    def _slot_dict(self, slot: str, color: Optional[str]) -> dict[str, Any]:
        d = self.slots[slot].to_dict(color)
        if self.mode == "remote_bot_vs_bot":
            d["connected"] = self._slot_alive(slot)
        return d

    def leave_remote(self, token: str) -> tuple[int, dict[str, Any]]:
        """Release the slot owned by `token` (called by the bridge on clean exit)."""
        if self.mode != "remote_bot_vs_bot":
            return 400, {"error": "Room is not in remote_bot_vs_bot mode."}
        with self._cond:
            for s_key in ("A", "B"):
                info = self.slots[s_key]
                if token and info.connected and info.token == token:
                    info.connected = False
                    info.token = ""
                    self._bump_seq()
                    self._cond.notify_all()
                    return 200, {"ok": True}
        return 401, {"error": "Invalid token."}

    def _config_dict(self) -> dict[str, Any]:
        return {
            "games": self.total_games,
            "swap_colors": self.swap_colors,
            "opening_mode": self.opening_mode,
            "time_limit_ms": self.time_limit_ms,
            "warn_ms": self.warn_ms,
            "delay_ms": self.delay_ms,
        }

    def _apply_options(self, options: dict[str, Any]) -> Optional[str]:
        """Validate and apply new match options. Returns an error message or None.

        All values are validated before any is applied (no partial updates).
        """
        updates: dict[str, Any] = {}
        try:
            if "games" in options:
                updates["total_games"] = parse_strict_int(options["games"], "games", min_value=1, max_value=100)
            if "time_limit_ms" in options:
                updates["time_limit_ms"] = parse_strict_int(
                    options["time_limit_ms"], "time_limit_ms", min_value=0, max_value=600000
                )
            if "warn_ms" in options:
                updates["warn_ms"] = parse_strict_int(options["warn_ms"], "warn_ms", min_value=0, max_value=600000)
            if "delay_ms" in options:
                updates["delay_ms"] = parse_strict_int(options["delay_ms"], "delay_ms", min_value=0, max_value=2000)
        except ValueError as exc:
            return str(exc)
        if "swap_colors" in options:
            if not isinstance(options["swap_colors"], bool):
                return "swap_colors must be a boolean."
            updates["swap_colors"] = options["swap_colors"]
        if "opening_mode" in options:
            if options["opening_mode"] not in ("none", "suite"):
                return "opening_mode must be 'none' or 'suite'."
            updates["opening_mode"] = options["opening_mode"]
        for key, val in updates.items():
            setattr(self, key, val)
        return None

    def _games_side_names(self) -> tuple[str, str]:
        """Bot A/B names as they were during the recorded games (slots may have been re-joined)."""
        g = self.games[0]
        if g.black_side == "A":
            return g.black_name, g.white_name
        return g.white_name, g.black_name

    def _archive_round(self) -> None:
        """Move finished/stopped games into `rounds` before a restart (caller holds the lock)."""
        if not self.games:
            return
        self.rounds.append(
            {
                "round": (self.rounds[-1]["round"] + 1) if self.rounds else 1,
                "config": self._round_config or self._config_dict(),
                "summary": self._compute_summary(self._games_side_names()),
                "games": [g.to_dict() for g in self.games],
            }
        )
        del self.rounds[:-MAX_ROUNDS]

    def round_detail(self, number: int) -> Optional[dict[str, Any]]:
        with self._lock:
            for rd in self.rounds:
                if rd["round"] == number:
                    return dict(rd)
        return None

    def snapshot(self) -> dict[str, Any]:
        with self._lock:
            color_a: Optional[str] = None
            color_b: Optional[str] = None
            if self.current_game is not None:
                color_a = "BLACK" if self.current_game.black_side == "A" else "WHITE"
                color_b = "BLACK" if self.current_game.black_side == "B" else "WHITE"

            return {
                "code": self.code,
                "mode": self.mode,
                "status": self.status,
                "error": self.error_message,
                "bot_thinking": self.bot_thinking,
                "seq": self.seq,
                "config": {
                    **self._config_dict(),
                    "human_color": self.human_color,
                    "adaptive": self.adaptive,
                    "bot_strength": self.bot_strength,
                    "bot_rating": self.bot_rating,
                },
                "rounds": [
                    {"round": rd["round"], "config": rd["config"], "summary": rd["summary"], "games": len(rd["games"])}
                    for rd in self.rounds
                ],
                "slots": {
                    "A": self._slot_dict("A", color_a),
                    "B": self._slot_dict("B", color_b),
                },
                "current_game_index": self.current_game.game_index if self.current_game else len(self.games),
                "total_games": self.total_games,
                "current_game": self.current_game.to_snapshot() if self.current_game else None,
                "games": [g.to_dict() for g in self.games],
                "summary": self._compute_summary(),
            }

    # ------------------------------------------------------------------
    # Start / Stop Controls
    # ------------------------------------------------------------------
    def start(self, options: Optional[dict[str, Any]] = None) -> tuple[int, dict[str, Any]]:
        proc_to_close: Optional[BotProcess] = None
        need_bot_move = False
        with self._lock:
            if self.status == "running":
                return 200, self.snapshot()

            if options and self.mode != "human_vs_bot":
                err = self._apply_options(options)
                if err is not None:
                    return 400, {"error": err}

            if self.mode == "human_vs_bot":
                bot_cfg = self.slots["B"].bot_config
                if bot_cfg is None:
                    return 400, {"error": "No local bot executable configured for human_vs_bot room."}
                self._stop_event.clear()
                self.error_message = ""
                # If previous game finished, detach old handle to close outside lock and start fresh
                if self.current_game is None or self.current_game.status == "finished":
                    proc_to_close = self._human_bot_proc
                    self._human_bot_proc = None
                    if proc_to_close is not None:
                        self._active_procs.discard(proc_to_close)
                    self._init_human_game(game_index=len(self.games) + 1)
                self.status = "running"
                self._bump_seq()
                human_stone = Stone.BLACK if self.human_color == "BLACK" else Stone.WHITE
                need_bot_move = (
                    self.current_game is not None
                    and self.current_game.status == "ongoing"
                    and self.current_game.board.next_stone != human_stone
                )

            elif self.mode == "local_bot_vs_bot":
                if self.slots["A"].bot_config is None or self.slots["B"].bot_config is None:
                    return 400, {"error": "Both Bot A and Bot B executables must be configured."}
                self._stop_event.clear()
                self.error_message = ""
                self._archive_round()
                self._round_config = self._config_dict()
                self.games.clear()
                self.current_game = None
                self.status = "running"
                self._bump_seq()
                self._worker = threading.Thread(
                    target=self._run_local_match,
                    name=f"room-{self.code}-local",
                    daemon=True,
                )
                self._worker.start()
                return 200, self.snapshot()

            elif self.mode == "remote_bot_vs_bot":
                if not (self._slot_alive("A") and self._slot_alive("B")):
                    return 400, {"error": "Both Slot A and Slot B remote bots must be connected before starting."}
                self._stop_event.clear()
                self.error_message = ""
                self._archive_round()
                self._round_config = self._config_dict()
                for s_key in ("A", "B"):
                    self._slot_events[s_key].clear()  # drop stale events; seq keeps increasing
                self.games.clear()
                self.current_game = None
                self._processed_turns.clear()
                self.status = "running"
                self._bump_seq()
                self._worker = threading.Thread(
                    target=self._run_remote_match,
                    name=f"room-{self.code}-remote",
                    daemon=True,
                )
                self._worker.start()
                return 200, self.snapshot()
            else:
                return 400, {"error": f"Unknown mode: {self.mode}"}

        # Outside lock: close previous subprocess handle so status polling never blocks
        if proc_to_close is not None:
            self._close_proc(proc_to_close)

        # Outside lock for human_vs_bot if bot goes first
        if need_bot_move:
            with self._human_bot_move_op_lock:
                self._play_human_mode_bot_turn(last_human_move=None)
        return 200, self.snapshot()

    def stop(self) -> dict[str, Any]:
        with self._cond:
            self._stop_event.set()
            was_running = self.status == "running"
            if was_running or self.status == "waiting":
                self.status = "stopped"
            self.bot_thinking = False
            self._pending_turn_id = None
            self._pending_turn_slot = None

            procs_to_close = list(self._active_procs)
            self._active_procs.clear()
            if self._human_bot_proc is not None:
                if self._human_bot_proc not in procs_to_close:
                    procs_to_close.append(self._human_bot_proc)
                self._human_bot_proc = None

            if self.mode == "remote_bot_vs_bot":
                # Keep bots connected so the next round can start without reconnecting.
                for slot in ("A", "B"):
                    if self.slots[slot].connected:
                        self._push_remote_event(slot, {"type": "match_over", "reason": "stopped"})

            self._bump_seq()
            self._cond.notify_all()

        # Close all collected subprocess handles OUTSIDE the lock
        for proc in procs_to_close:
            try:
                self._close_proc(proc)
            except Exception:
                pass

        worker = self._worker
        if worker is not None and worker.is_alive() and worker is not threading.current_thread():
            worker.join(timeout=2.0)

        return self.snapshot()

    # ------------------------------------------------------------------
    # Human vs Bot Controls
    # ------------------------------------------------------------------
    def _ensure_human_bot_process(
        self,
        opening_moves_before_turn: list[tuple[int, int]],
        bot_stone: Stone,
    ) -> Optional[BotProcess]:
        with self._lock:
            if self._human_bot_proc is not None and self._human_bot_proc.proc.poll() is None:
                return self._human_bot_proc

        bot_cfg = self.slots["B"].bot_config
        assert bot_cfg is not None
        opening_arg: Optional[str] = None
        if opening_moves_before_turn:
            opening_arg = ";".join(f"{r},{c}" for r, c in opening_moves_before_turn)

        cmd = bot_cfg.build_command(opening_arg)
        proc = BotProcess(cmd, expect_debug=bot_cfg.expects_debug)
        self._register_proc(proc)
        role_code = "0" if bot_stone == Stone.BLACK else "1"
        if not proc.send_line(role_code):
            self._close_proc(proc)
            return None

        with self._lock:
            self._human_bot_proc = proc
        return proc

    def _play_human_mode_bot_turn(self, last_human_move: Optional[tuple[int, int]]) -> None:
        with self._lock:
            if self.current_game is None or self.current_game.status != "ongoing":
                return
            g = self.current_game
            bot_stone = Stone.WHITE if self.human_color == "BLACK" else Stone.BLACK
            if g.board.next_stone != bot_stone:
                return
            # Moves prior to last_human_move (if last_human_move was just played)
            all_coords = [(r, c) for (r, c, _s) in g.board.moves]
            prior_coords = all_coords[:-1] if last_human_move is not None else all_coords
            turn_num = len(g.board.moves) + 1
            self.bot_thinking = True
            self._bump_seq()

        proc: Optional[BotProcess] = None
        try:
            proc = self._ensure_human_bot_process(prior_coords, bot_stone)
            if proc is None:
                with self._lock:
                    self.bot_thinking = False
                    self._finalize_current_game(
                        bot_stone.opponent(),
                        REASON_CRASH,
                        "Failed to start local bot process",
                    )
                    self.status = "finished"
                return

            if last_human_move is not None:
                if not proc.send_line(f"PLAYER, {last_human_move[0]}, {last_human_move[1]}"):
                    self._close_proc(proc)
                    with self._lock:
                        self._human_bot_proc = None
                        self.bot_thinking = False
                        self._finalize_current_game(
                            bot_stone.opponent(),
                            REASON_CRASH,
                            "Bot pipe closed while sending human move",
                        )
                        self.status = "finished"
                    return

            read_res = proc.read_move(self.time_limit_ms)
            metrics: Optional[dict[str, Any]] = None
            if read_res.status == "OK" and read_res.move is not None:
                metrics = proc.pop_turn_metrics(read_res.move)

            with self._lock:
                self.bot_thinking = False
                if self._stop_event.is_set() or self.current_game is None or self.current_game.status != "ongoing":
                    return
                g = self.current_game

                if read_res.status != "OK" or read_res.move is None:
                    if read_res.status == REASON_TIMEOUT:
                        g.moves.append(
                            TurnRecord(
                                turn=turn_num,
                                color=bot_stone.label,
                                side="B",
                                row=-1,
                                col=-1,
                                is_opening=False,
                                time_ms=read_res.elapsed_ms,
                                metrics=None,
                            )
                        )
                    self._finalize_current_game(bot_stone.opponent(), read_res.status, read_res.detail)
                    self.status = "finished"
                    should_close = True
                else:
                    r, c = read_res.move
                    move_res = g.board.play(r, c, bot_stone)
                    g.moves.append(
                        TurnRecord(
                            turn=turn_num,
                            color=bot_stone.label,
                            side="B",
                            row=r,
                            col=c,
                            is_opening=False,
                            time_ms=read_res.elapsed_ms,
                            metrics=metrics,
                        )
                    )
                    should_close = False
                    if move_res.outcome == MoveOutcome.BLACK_WIN:
                        self._finalize_current_game(Stone.BLACK, REASON_FIVE_IN_A_ROW, move_res.reason)
                        self.status = "finished"
                        should_close = True
                    elif move_res.outcome == MoveOutcome.WHITE_WIN:
                        self._finalize_current_game(Stone.WHITE, REASON_FIVE_IN_A_ROW, move_res.reason)
                        self.status = "finished"
                        should_close = True
                    elif move_res.outcome == MoveOutcome.DRAW:
                        self._finalize_current_game(None, REASON_DRAW, move_res.reason)
                        self.status = "finished"
                        should_close = True
                    elif move_res.outcome == MoveOutcome.FORBIDDEN_BLACK:
                        self._finalize_current_game(Stone.WHITE, REASON_FORBIDDEN_BLACK, move_res.reason)
                        self.status = "finished"
                        should_close = True
                    elif move_res.outcome == MoveOutcome.INVALID_MOVE:
                        self._finalize_current_game(bot_stone.opponent(), REASON_INVALID_MOVE, move_res.reason)
                        self.status = "finished"
                        should_close = True
                    else:
                        self._bump_seq()

            if should_close:
                self._close_proc(proc)
                with self._lock:
                    if self._human_bot_proc is proc:
                        self._human_bot_proc = None
        except OSError as exc:
            self._close_proc(proc)
            with self._lock:
                self._human_bot_proc = None
                self.bot_thinking = False
                if self.current_game is not None and self.current_game.status == "ongoing":
                    self._finalize_current_game(bot_stone.opponent(), REASON_CRASH, str(exc))
                    self.status = "finished"

    def play_human_move(self, row: int, col: int) -> tuple[int, dict[str, Any]]:
        if self.mode != "human_vs_bot":
            return 400, {"error": "human-move is only valid in human_vs_bot mode."}

        with self._human_bot_move_op_lock:
            with self._lock:
                if self.slots["B"].bot_config is None:
                    return 400, {"error": "No local bot configured."}
                if self.status == "waiting":
                    self._stop_event.clear()
                    self.status = "running"
                if self.current_game is None or self.current_game.status != "ongoing":
                    return 400, {"error": "No ongoing game. Click Start to begin a new game."}

                g = self.current_game
                human_stone = Stone.BLACK if self.human_color == "BLACK" else Stone.WHITE
                if g.board.next_stone != human_stone:
                    return 409, {"error": "It is not the human player's turn."}
                if not in_bounds(row, col):
                    return 400, {"error": f"Coordinates out of bounds: ({row}, {col})"}
                if not g.board.is_empty(row, col):
                    return 400, {"error": f"Cell already occupied: ({row}, {col})"}

                turn_num = len(g.board.moves) + 1
                move_res = g.board.play(row, col, human_stone)
                g.moves.append(
                    TurnRecord(
                        turn=turn_num,
                        color=human_stone.label,
                        side="A",
                        row=row,
                        col=col,
                        is_opening=False,
                        time_ms=0.0,
                        metrics=None,
                    )
                )

                game_ended = False
                proc_to_close: Optional[BotProcess] = None
                if move_res.outcome == MoveOutcome.BLACK_WIN:
                    self._finalize_current_game(Stone.BLACK, REASON_FIVE_IN_A_ROW, move_res.reason)
                    self.status = "finished"
                    game_ended = True
                elif move_res.outcome == MoveOutcome.WHITE_WIN:
                    self._finalize_current_game(Stone.WHITE, REASON_FIVE_IN_A_ROW, move_res.reason)
                    self.status = "finished"
                    game_ended = True
                elif move_res.outcome == MoveOutcome.DRAW:
                    self._finalize_current_game(None, REASON_DRAW, move_res.reason)
                    self.status = "finished"
                    game_ended = True
                elif move_res.outcome == MoveOutcome.FORBIDDEN_BLACK:
                    self._finalize_current_game(Stone.WHITE, REASON_FORBIDDEN_BLACK, move_res.reason)
                    self.status = "finished"
                    game_ended = True
                else:
                    self._bump_seq()

                if game_ended:
                    proc_to_close = self._human_bot_proc
                    self._human_bot_proc = None
                    if proc_to_close is not None:
                        self._active_procs.discard(proc_to_close)

            if game_ended:
                if proc_to_close is not None:
                    self._close_proc(proc_to_close)
                return 200, self.snapshot()

            # Bot replies synchronously (other GET polls remain non-blocking!)
            self._play_human_mode_bot_turn(last_human_move=(row, col))
            return 200, self.snapshot()

    def undo_human_move(self) -> tuple[int, dict[str, Any]]:
        if self.mode != "human_vs_bot":
            return 400, {"error": "undo is only valid in human_vs_bot mode."}

        with self._human_bot_move_op_lock:
            # Detach persistent bot process under lock and close outside lock;
            # it will respawn cleanly via --opening on next move.
            with self._lock:
                proc_to_close = self._human_bot_proc
                self._human_bot_proc = None
                if proc_to_close is not None:
                    self._active_procs.discard(proc_to_close)
            if proc_to_close is not None:
                self._close_proc(proc_to_close)
            with self._lock:
                if self.current_game is None:
                    return 400, {"error": "No active game to undo."}

                g = self.current_game
                if not g.moves:
                    return 400, {"error": "No moves to undo."}

                # If the game had just finished, reopen it and remove its finished record
                if g.status == "finished":
                    if self.games and self.games[-1].game_index == g.game_index:
                        self.games.pop()
                    g.status = "ongoing"
                    g.winner = None
                    g.winner_color = None
                    g.winner_name = None
                    g.reason = ""
                    g.detail = ""
                    self.status = "running"

                human_stone = Stone.BLACK if self.human_color == "BLACK" else Stone.WHITE

                # Pop up to 2 moves (bot + human) to get back to human's turn
                undone = 0
                while g.moves and undone < 2:
                    last_rec = g.moves.pop()
                    # Only pop from board if it was actually placed on board (not timeout/forbidden)
                    if last_rec.row >= 0 and last_rec.col >= 0 and g.board.moves:
                        br, bc, _ = g.board.moves[-1]
                        if br == last_rec.row and bc == last_rec.col:
                            g.board.undo()
                    undone += 1
                    if g.board.next_stone == human_stone:
                        break

                self._bump_seq()
                return 200, self.snapshot()

    # ------------------------------------------------------------------
    # Local Bot vs Bot Match Worker
    # ------------------------------------------------------------------
    def _run_local_match(self) -> None:
        bot_a = self.slots["A"].bot_config
        bot_b = self.slots["B"].bot_config
        assert bot_a is not None and bot_b is not None

        schedule = build_match_schedule(self.total_games, self.swap_colors, self.opening_mode)
        try:
            for idx, (a_is_black, opening) in enumerate(schedule, start=1):
                if self._stop_event.is_set():
                    break
                self._play_local_game(idx, bot_a, bot_b, a_is_black, opening)
                if self._stop_event.is_set():
                    break
        except Exception as exc:
            with self._lock:
                self.error_message = str(exc)
                self.status = "error"
                self._bump_seq()
            return
        finally:
            self._close_all_procs()

        with self._lock:
            if self.status == "running":
                self.status = "stopped" if self._stop_event.is_set() else "finished"
                self._bump_seq()

    def _play_local_game(
        self,
        game_index: int,
        bot_a: BotConfig,
        bot_b: BotConfig,
        a_is_black: bool,
        opening: Optional[Opening],
    ) -> None:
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

        with self._lock:
            self.current_game = ActiveGameState(
                game_index=game_index,
                black_side=black_side,
                white_side=white_side,
                black_name=black_cfg.display_name,
                white_name=white_cfg.display_name,
                opening_name=opening_name,
                opening_moves=opening_moves_list,
                board=board,
                moves=turns,
            )
            self._bump_seq()

        black_proc: Optional[BotProcess] = None
        white_proc: Optional[BotProcess] = None
        try:
            try:
                black_proc = BotProcess(
                    black_cfg.build_command(opening_arg),
                    expect_debug=black_cfg.expects_debug,
                )
                self._register_proc(black_proc)
            except OSError as exc:
                with self._lock:
                    self._finalize_current_game(Stone.WHITE, REASON_CRASH, f"Failed to launch BLACK: {exc}")
                return

            try:
                white_proc = BotProcess(
                    white_cfg.build_command(opening_arg),
                    expect_debug=white_cfg.expects_debug,
                )
                self._register_proc(white_proc)
            except OSError as exc:
                with self._lock:
                    self._finalize_current_game(Stone.BLACK, REASON_CRASH, f"Failed to launch WHITE: {exc}")
                return

            procs = {Stone.BLACK: black_proc, Stone.WHITE: white_proc}
            sides = {Stone.BLACK: black_side, Stone.WHITE: white_side}

            first_to_act = board.next_stone
            waiting_stone = first_to_act.opponent()
            role_code = {Stone.BLACK: "0", Stone.WHITE: "1"}

            if not procs[waiting_stone].send_line(role_code[waiting_stone]):
                with self._lock:
                    self._finalize_current_game(
                        waiting_stone.opponent(),
                        REASON_CRASH,
                        f"Failed to send role '{role_code[waiting_stone]}' to {waiting_stone.label}",
                    )
                return

            if not procs[first_to_act].send_line(role_code[first_to_act]):
                with self._lock:
                    self._finalize_current_game(
                        first_to_act.opponent(),
                        REASON_CRASH,
                        f"Failed to send role '{role_code[first_to_act]}' to {first_to_act.label}",
                    )
                return

            while not self._stop_event.is_set():
                mover = board.next_stone
                opponent = mover.opponent()
                mover_proc = procs[mover]
                opp_proc = procs[opponent]
                turn_num = len(board.moves) + 1

                read_res = mover_proc.read_move(self.time_limit_ms)
                if self._stop_event.is_set():
                    return

                if read_res.status != "OK" or read_res.move is None:
                    with self._lock:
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
                        self._finalize_current_game(opponent, read_res.status, read_res.detail)
                    return

                r, c = read_res.move
                metrics = mover_proc.pop_turn_metrics((r, c))

                with self._lock:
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
                    if move_res.outcome == MoveOutcome.BLACK_WIN:
                        self._finalize_current_game(Stone.BLACK, REASON_FIVE_IN_A_ROW, move_res.reason)
                        return
                    if move_res.outcome == MoveOutcome.WHITE_WIN:
                        self._finalize_current_game(Stone.WHITE, REASON_FIVE_IN_A_ROW, move_res.reason)
                        return
                    if move_res.outcome == MoveOutcome.DRAW:
                        self._finalize_current_game(None, REASON_DRAW, move_res.reason)
                        return
                    if move_res.outcome == MoveOutcome.FORBIDDEN_BLACK:
                        self._finalize_current_game(Stone.WHITE, REASON_FORBIDDEN_BLACK, move_res.reason)
                        return
                    if move_res.outcome == MoveOutcome.INVALID_MOVE:
                        self._finalize_current_game(opponent, REASON_INVALID_MOVE, move_res.reason)
                        return
                    self._bump_seq()

                if self.delay_ms > 0:
                    if self._stop_event.wait(self.delay_ms / 1000.0):
                        return

                if not opp_proc.send_line(f"PLAYER, {r}, {c}"):
                    with self._lock:
                        self._finalize_current_game(
                            mover,
                            REASON_CRASH,
                            f"Failed to send move ({r}, {c}) to {opponent.label}",
                        )
                    return
        finally:
            self._close_proc(black_proc)
            self._close_proc(white_proc)

    # ------------------------------------------------------------------
    # Remote Bot vs Bot (Long Polling + turn_id Idempotency)
    # ------------------------------------------------------------------
    def join_remote(self, name: str, preferred_slot: Optional[str] = None) -> tuple[int, dict[str, Any]]:
        if self.mode != "remote_bot_vs_bot":
            return 400, {"error": "Room is not in remote_bot_vs_bot mode."}

        with self._lock:
            target: Optional[str] = None
            if preferred_slot:
                pref = preferred_slot.upper()
                if pref not in ("A", "B"):
                    return 400, {"error": "Invalid slot. Must be 'A' or 'B'."}
                if not self._slot_alive(pref):
                    target = pref
                else:
                    return 409, {"error": f"Slot {pref} is already occupied."}
            else:
                for candidate in ("A", "B"):
                    if not self._slot_alive(candidate):
                        target = candidate
                        break

            if target is None:
                return 409, {"error": "Room is full (both Slot A and Slot B are occupied)."}

            token = secrets.token_urlsafe(24)
            clean_name = (name or "").strip() or f"RemoteBot-{target}"
            slot_info = self.slots[target]
            slot_info.name = clean_name
            slot_info.connected = True
            slot_info.token = token
            slot_info.last_seen = time.time()
            self._bump_seq()

            return 200, {
                "room_code": self.code,
                "slot": target,
                "token": token,
                "name": clean_name,
            }

    def poll_remote(
        self,
        slot: str,
        token: str,
        after_seq: int,
        timeout_s: float = 15.0,
    ) -> tuple[int, dict[str, Any]]:
        if self.mode != "remote_bot_vs_bot":
            return 400, {"error": "Room is not in remote_bot_vs_bot mode."}
        slot = slot.upper()
        if slot not in ("A", "B"):
            return 400, {"error": "Invalid slot."}

        deadline = time.monotonic() + max(0.1, timeout_s)
        with self._cond:
            slot_info = self.slots[slot]
            if not token or not slot_info.token or slot_info.token != token:
                return 401, {"error": "Invalid slot or token."}
            if slot_info.connected:
                slot_info.last_seen = time.time()

            while True:
                events = self._slot_events[slot]
                for ev in events:
                    if int(ev["seq"]) > after_seq:
                        if slot_info.connected:
                            slot_info.last_seen = time.time()
                        return 200, dict(ev)

                if not slot_info.connected:
                    return 410, {"error": "Slot was released by the server."}

                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    slot_info.last_seen = time.time()
                    return 200, {"type": "wait", "seq": after_seq}

                self._cond.wait(timeout=remaining)

    def submit_remote_move(self, body: dict[str, Any]) -> tuple[int, dict[str, Any]]:
        if self.mode != "remote_bot_vs_bot":
            return 400, {"error": "Room is not in remote_bot_vs_bot mode."}

        token = str(body.get("token") or "")
        turn_id = str(body.get("turn_id") or "")
        if not token or not turn_id:
            return 400, {"error": "Missing token or turn_id."}

        # Validate bot_time_ms strictly (reject NaN, Inf, negative, bool, non-numeric)
        raw_bot_time = body.get("bot_time_ms")
        if raw_bot_time is None:
            bot_time_ms = 0.0
        else:
            try:
                bot_time_ms = parse_non_negative_float(raw_bot_time, "bot_time_ms")
            except ValueError as exc:
                return 400, {"error": str(exc)}

        err_val = body.get("error")
        row_val: Optional[int] = None
        col_val: Optional[int] = None
        if not err_val:
            try:
                row_val = parse_strict_int(body.get("row"), "row")
                col_val = parse_strict_int(body.get("col"), "col")
            except ValueError as exc:
                return 400, {"error": str(exc)}
        else:
            if body.get("row") is not None:
                try:
                    row_val = parse_strict_int(body.get("row"), "row")
                except ValueError as exc:
                    return 400, {"error": str(exc)}
            if body.get("col") is not None:
                try:
                    col_val = parse_strict_int(body.get("col"), "col")
                except ValueError as exc:
                    return 400, {"error": str(exc)}

        clean_metrics = sanitize_metrics(body.get("metrics"))

        with self._cond:
            # Verify token belongs to one of the connected slots
            caller_slot: Optional[str] = None
            for s_key in ("A", "B"):
                if self.slots[s_key].connected and self.slots[s_key].token == token:
                    caller_slot = s_key
                    self.slots[s_key].last_seen = time.time()
                    break
            if caller_slot is None:
                return 401, {"error": "Invalid token."}

            # Strict turn_id idempotency: retries return 200 without re-applying!
            if turn_id in self._processed_turns:
                cached = dict(self._processed_turns[turn_id])
                cached["duplicate"] = True
                return 200, cached

            if self._pending_turn_id != turn_id or self._pending_turn_slot != caller_slot:
                return 409, {
                    "error": f"Stale or unexpected turn_id {turn_id!r} for slot {caller_slot}.",
                }

            result = {
                "turn_id": turn_id,
                "slot": caller_slot,
                "row": row_val,
                "col": col_val,
                "bot_time_ms": bot_time_ms,
                "metrics": clean_metrics,
                "error": err_val,
                "detail": str(body.get("detail") or ""),
            }
            resp = {"accepted": True, "duplicate": False, "turn_id": turn_id}
            self._processed_turns[turn_id] = resp
            self._pending_turn_result = result
            self._pending_turn_id = None
            self._pending_turn_slot = None
            self._cond.notify_all()
            return 200, resp

    def _run_remote_match(self) -> None:
        schedule = build_match_schedule(self.total_games, self.swap_colors, self.opening_mode)
        try:
            for idx, (a_is_black, opening) in enumerate(schedule, start=1):
                if self._stop_event.is_set():
                    break
                self._play_remote_game(idx, a_is_black, opening)
                if self._stop_event.is_set():
                    break
        except Exception as exc:
            with self._lock:
                self.error_message = str(exc)
                self.status = "error"
                self._bump_seq()
        finally:
            with self._cond:
                if self.status == "running":
                    self.status = "stopped" if self._stop_event.is_set() else "finished"
                self._pending_turn_id = None
                self._pending_turn_slot = None
                for slot in ("A", "B"):
                    if self.slots[slot].connected:
                        self._push_remote_event(slot, {"type": "match_over"})
                self._bump_seq()
                self._cond.notify_all()

    def _play_remote_game(
        self,
        game_index: int,
        a_is_black: bool,
        opening: Optional[Opening],
    ) -> None:
        black_side, white_side = ("A", "B") if a_is_black else ("B", "A")
        black_name = self.slots[black_side].name
        white_name = self.slots[white_side].name

        board = RenjuBoard()
        turns: list[TurnRecord] = []
        opening_arg = ""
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

        with self._lock:
            self.current_game = ActiveGameState(
                game_index=game_index,
                black_side=black_side,
                white_side=white_side,
                black_name=black_name,
                white_name=white_name,
                opening_name=opening_name,
                opening_moves=opening_moves_list,
                board=board,
                moves=turns,
            )
            self._bump_seq()

        sides = {Stone.BLACK: black_side, Stone.WHITE: white_side}
        first_to_act = board.next_stone

        # Notify both remote bridges to spawn fresh bot subprocesses
        for stone_color, slot_key in ((Stone.BLACK, black_side), (Stone.WHITE, white_side)):
            opp_name = white_name if stone_color == Stone.BLACK else black_name
            self._push_remote_event(
                slot_key,
                {
                    "type": "new_game",
                    "game_index": game_index,
                    "my_color": stone_color.label,
                    "opponent_name": opp_name,
                    "first_to_act": stone_color == first_to_act,
                    "opening_name": opening_name,
                    "opening_arg": opening_arg,
                    "opening_moves": opening_moves_list,
                    "time_limit_ms": self.time_limit_ms,
                },
            )

        last_played_move: Optional[list[int]] = None
        network_safety_s = (self.time_limit_ms / 1000.0 + 15.0) if self.time_limit_ms > 0 else 60.0

        def finish_and_notify(winner_stone: Optional[Stone], reason: str, detail: str = "") -> None:
            with self._lock:
                rec = self._finalize_current_game(winner_stone, reason, detail)
            for s_key in ("A", "B"):
                self._push_remote_event(
                    s_key,
                    {
                        "type": "game_over",
                        "game_index": game_index,
                        "winner": rec.winner,
                        "winner_color": rec.winner_color,
                        "winner_name": rec.winner_name,
                        "reason": rec.reason,
                        "detail": rec.detail,
                    },
                )

        while not self._stop_event.is_set():
            mover = board.next_stone
            opponent = mover.opponent()
            mover_slot = sides[mover]
            turn_num = len(board.moves) + 1
            turn_id = f"{self.code}-g{game_index}-t{turn_num}-{uuid.uuid4().hex[:8]}"

            with self._cond:
                self._pending_turn_id = turn_id
                self._pending_turn_slot = mover_slot
                self._pending_turn_result = None

            self._push_remote_event(
                mover_slot,
                {
                    "type": "your_turn",
                    "game_index": game_index,
                    "turn_num": turn_num,
                    "turn_id": turn_id,
                    "opponent_move": last_played_move,
                    "time_limit_ms": self.time_limit_ms,
                },
            )

            # Wait for remote bot submission or safety timeout
            deadline = time.monotonic() + network_safety_s
            submitted: Optional[dict[str, Any]] = None
            with self._cond:
                while not self._stop_event.is_set():
                    if self._pending_turn_result is not None and self._pending_turn_result["turn_id"] == turn_id:
                        submitted = self._pending_turn_result
                        self._pending_turn_result = None
                        break
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        self._pending_turn_id = None
                        self._pending_turn_slot = None
                        break
                    self._cond.wait(timeout=remaining)

            if self._stop_event.is_set():
                return

            if submitted is None:
                with self._lock:
                    turns.append(
                        TurnRecord(
                            turn=turn_num,
                            color=mover.label,
                            side=mover_slot,
                            row=-1,
                            col=-1,
                            is_opening=False,
                            time_ms=round(network_safety_s * 1000.0, 2),
                            metrics=None,
                        )
                    )
                finish_and_notify(
                    opponent,
                    REASON_TIMEOUT,
                    f"Network safety timeout ({network_safety_s:.1f}s) waiting for Slot {mover_slot}",
                )
                return

            raw_bt = submitted.get("bot_time_ms")
            try:
                bot_time_ms = 0.0 if raw_bt is None else parse_non_negative_float(raw_bt, "bot_time_ms")
            except ValueError:
                finish_and_notify(opponent, REASON_INVALID_MOVE, f"Invalid bot_time_ms: {raw_bt!r}")
                return
            err = submitted.get("error")
            detail = str(submitted.get("detail") or "")

            if err:
                err_str = str(err).upper()
                if err_str == REASON_TIMEOUT:
                    with self._lock:
                        turns.append(
                            TurnRecord(
                                turn=turn_num,
                                color=mover.label,
                                side=mover_slot,
                                row=-1,
                                col=-1,
                                is_opening=False,
                                time_ms=bot_time_ms,
                                metrics=None,
                            )
                        )
                    finish_and_notify(opponent, REASON_TIMEOUT, detail or "Remote bot timeout")
                elif err_str == REASON_INVALID_MOVE:
                    finish_and_notify(opponent, REASON_INVALID_MOVE, detail or "Remote bot invalid move")
                else:
                    finish_and_notify(opponent, REASON_CRASH, detail or f"Remote bot error: {err_str}")
                return

            if self.time_limit_ms > 0 and bot_time_ms > self.time_limit_ms:
                with self._lock:
                    turns.append(
                        TurnRecord(
                            turn=turn_num,
                            color=mover.label,
                            side=mover_slot,
                            row=-1,
                            col=-1,
                            is_opening=False,
                            time_ms=bot_time_ms,
                            metrics=submitted.get("metrics"),
                        )
                    )
                finish_and_notify(
                    opponent,
                    REASON_TIMEOUT,
                    f"Remote bot_time_ms={bot_time_ms:.1f}ms exceeded {self.time_limit_ms}ms limit",
                )
                return

            raw_r = submitted.get("row")
            raw_c = submitted.get("col")
            if not _is_strict_int(raw_r) or not _is_strict_int(raw_c):
                finish_and_notify(opponent, REASON_INVALID_MOVE, f"Non-integer coordinates: ({raw_r}, {raw_c})")
                return

            r, c = raw_r, raw_c
            metrics = submitted.get("metrics")

            with self._lock:
                move_res = board.play(r, c, mover)
                turns.append(
                    TurnRecord(
                        turn=turn_num,
                        color=mover.label,
                        side=mover_slot,
                        row=r,
                        col=c,
                        is_opening=False,
                        time_ms=bot_time_ms,
                        metrics=metrics,
                    )
                )
                self._bump_seq()

            if move_res.outcome == MoveOutcome.BLACK_WIN:
                finish_and_notify(Stone.BLACK, REASON_FIVE_IN_A_ROW, move_res.reason)
                return
            if move_res.outcome == MoveOutcome.WHITE_WIN:
                finish_and_notify(Stone.WHITE, REASON_FIVE_IN_A_ROW, move_res.reason)
                return
            if move_res.outcome == MoveOutcome.DRAW:
                finish_and_notify(None, REASON_DRAW, move_res.reason)
                return
            if move_res.outcome == MoveOutcome.FORBIDDEN_BLACK:
                finish_and_notify(Stone.WHITE, REASON_FORBIDDEN_BLACK, move_res.reason)
                return
            if move_res.outcome == MoveOutcome.INVALID_MOVE:
                finish_and_notify(opponent, REASON_INVALID_MOVE, move_res.reason)
                return

            last_played_move = [r, c]
            if self.delay_ms > 0:
                if self._stop_event.wait(self.delay_ms / 1000.0):
                    return


class RoomManager:
    """In-memory registry of active match rooms."""

    def __init__(
        self,
        repo_root: Optional[Path] = None,
        remote_only: bool = False,
        allowed_executables: Optional[Iterable[str | Path]] = None,
        trusted_executables: Optional[Iterable[str | Path]] = None,
        room_idle_timeout_s: float = DEFAULT_ROOM_IDLE_TIMEOUT_S,
    ) -> None:
        # 	rusted_executables is programmatic-only (tests/embedding): such executables
        # skip CLI-flag validation. It is intentionally NOT exposed through the CLI.
        self.repo_root = repo_root or _REPO_ROOT
        self.remote_only = bool(remote_only)
        self.room_idle_timeout_s = max(0.0, float(room_idle_timeout_s))
        self._trusted_keys: set[str] = set()
        self._extra_allowed_executables: dict[str, str] = {}
        for exe in trusted_executables or ():
            resolved = resolve_executable_realpath(str(exe), self.repo_root)
            if resolved is not None:
                self._trusted_keys.add(resolved[0])
                self._extra_allowed_executables[resolved[0]] = resolved[1]
        for exe in allowed_executables or ():
            resolved = resolve_executable_realpath(str(exe), self.repo_root)
            if resolved is not None:
                key, real = resolved
                self._extra_allowed_executables[key] = real
        self._lock = threading.RLock()
        self._rooms: dict[str, MatchRoom] = {}
        # Server-side adaptive bot strength state (starts at Lv.3 midpoint).
        ladder = load_ladder_data(self.repo_root)
        lv3 = next((lv for lv in ladder["levels"] if lv["level"] == 3), None)
        self._adaptive_default_strength = int(lv3["strength"]) if lv3 else 50
        self._adaptive_strength = self._adaptive_default_strength
        self._adaptive_games = 0
        self._adaptive_wins = 0
        self._adaptive_losses = 0
        self._adaptive_draws = 0
        self._adaptive_history: list[dict[str, Any]] = []

    def get_adaptive_state(self) -> dict[str, Any]:
        """Return current server-side adaptive bot strength & Elo state."""
        ladder = load_ladder_data(self.repo_root)
        with self._lock:
            s = self._adaptive_strength
            elo = interpolate_elo_for_strength(ladder["points"], s)
            return {
                "strength": s,
                "elo": elo,
                "games": self._adaptive_games,
                "wins": self._adaptive_wins,
                "losses": self._adaptive_losses,
                "draws": self._adaptive_draws,
                "history": list(self._adaptive_history[-10:]),
                "note": ladder["note"],
            }

    def update_adaptive_state(
        self,
        *,
        strength: Optional[int] = None,
        rating: Optional[float] = None,
        reset: bool = False,
    ) -> dict[str, Any]:
        """Manually adjust or reset server-side adaptive strength state."""
        ladder = load_ladder_data(self.repo_root)
        with self._lock:
            if reset:
                self._adaptive_strength = self._adaptive_default_strength
                self._adaptive_games = 0
                self._adaptive_wins = 0
                self._adaptive_losses = 0
                self._adaptive_draws = 0
                self._adaptive_history.clear()
            if rating is not None:
                self._adaptive_strength = interpolate_strength_for_elo(ladder["points"], float(rating))
            if strength is not None:
                self._adaptive_strength = max(0, min(100, int(strength)))
        return self.get_adaptive_state()

    def record_adaptive_result(self, human_won: Optional[bool], bot_strength: int) -> dict[str, Any]:
        """Adjust server-side adaptive strength after a completed human-vs-bot game."""
        ladder = load_ladder_data(self.repo_root)
        with self._lock:
            old_s = self._adaptive_strength
            old_elo = interpolate_elo_for_strength(ladder["points"], old_s)
            self._adaptive_games += 1
            if human_won is True:
                self._adaptive_wins += 1
                target_elo = old_elo + 120
                new_s = interpolate_strength_for_elo(ladder["points"], target_elo)
                if new_s <= old_s and old_s < 100:
                    new_s = min(100, old_s + 5)
                outcome = "win"
            elif human_won is False:
                self._adaptive_losses += 1
                target_elo = old_elo - 120
                new_s = interpolate_strength_for_elo(ladder["points"], target_elo)
                if new_s >= old_s and old_s > 0:
                    new_s = max(0, old_s - 5)
                outcome = "loss"
            else:
                self._adaptive_draws += 1
                new_s = old_s
                outcome = "draw"
            self._adaptive_strength = max(0, min(100, int(new_s)))
            new_elo = interpolate_elo_for_strength(ladder["points"], self._adaptive_strength)
            self._adaptive_history.append(
                {
                    "game": self._adaptive_games,
                    "outcome": outcome,
                    "played_strength": bot_strength,
                    "old_strength": old_s,
                    "new_strength": self._adaptive_strength,
                    "new_elo": new_elo,
                }
            )
            if len(self._adaptive_history) > 20:
                self._adaptive_history = self._adaptive_history[-20:]
        return self.get_adaptive_state()

    def register_local_executable(self, executable: str) -> Optional[dict[str, Any]]:
        """Register a locally-picked executable path in the runtime allowlist."""
        resolved = resolve_executable_realpath(executable, self.repo_root)
        if resolved is None:
            return None
        key, real = resolved
        with self._lock:
            self._extra_allowed_executables[key] = real
        return {"label": Path(real).name, "path": real, "exists": True}

    def list_local_bots(self) -> dict[str, Any]:
        """Discover local bots plus any user-picked executables from this session."""
        data = discover_local_bots(self.repo_root)
        exes = list(data.get("executables", []))
        seen = {os.path.normcase(os.path.realpath(str(e["path"]))) for e in exes}
        with self._lock:
            extras = [
                (k, v)
                for k, v in self._extra_allowed_executables.items()
                if k not in self._trusted_keys
            ]
        for key, real in extras:
            if key not in seen and Path(real).is_file():
                seen.add(key)
                exes.append({"label": Path(real).name, "path": real, "exists": True})
        data["executables"] = exes
        return data

    def _allowed_executable_map(self) -> dict[str, str]:
        allowed = dict(self._extra_allowed_executables)
        discovered = discover_local_bots(self.repo_root)
        for item in discovered.get("executables", []):
            resolved = resolve_executable_realpath(str(item.get("path") or ""), self.repo_root)
            if resolved is not None:
                key, real = resolved
                allowed[key] = real
        return allowed

    def _validate_local_bot(
        self,
        cfg: Optional[BotConfig],
    ) -> tuple[Optional[BotConfig], Optional[str]]:
        if cfg is None:
            return None, None
        resolved = resolve_executable_realpath(cfg.executable, self.repo_root)
        allowed = self._allowed_executable_map()
        if resolved is None or resolved[0] not in allowed:
            return None, f"Local bot executable is not allowed: {cfg.executable!r}"
        if resolved[0] not in self._trusted_keys:
            ok, err = validate_local_bot_args(cfg.args)
            if not ok:
                return None, err
        return BotConfig(executable=allowed[resolved[0]], args=cfg.args, name=cfg.name), None

    def _generate_code(self) -> str:
        for _ in range(1000):
            code = "".join(random.choice(ROOM_CODE_ALPHABET) for _ in range(4))
            if code not in self._rooms:
                return code
        raise RuntimeError("Exhausted room code space")

    def create_room(
        self,
        body: dict[str, Any],
        *,
        is_local_client: bool = True,
    ) -> tuple[int, dict[str, Any]]:
        self.cleanup_expired_rooms()
        mode = str(body.get("mode") or "human_vs_bot").strip()
        if mode not in ("human_vs_bot", "local_bot_vs_bot", "remote_bot_vs_bot"):
            return 400, {"error": f"Invalid mode: {mode!r}"}

        is_local_mode = mode in ("human_vs_bot", "local_bot_vs_bot")
        if is_local_mode:
            if self.remote_only:
                return 403, {"error": "Local bot modes are disabled when running with --remote-only."}
            if not is_local_client:
                return 403, {
                    "error": "Local bot execution is only permitted from direct loopback (localhost) clients."
                }

        default_games = 1 if mode == "human_vs_bot" else 2
        try:
            games = parse_strict_int(
                body.get("games", default_games),
                "games",
                min_value=1,
                max_value=100,
            )
        except ValueError as exc:
            return 400, {"error": str(exc)}

        swap_colors = bool(body.get("swap_colors", True))
        opening_mode = str(body.get("opening_mode") or "none").strip()
        if opening_mode not in ("none", "suite"):
            return 400, {"error": "opening_mode must be 'none' or 'suite'."}

        try:
            time_limit_ms = parse_strict_int(
                body.get("time_limit_ms", 2000),
                "time_limit_ms",
                min_value=0,
                max_value=600000,
            )
            warn_ms = parse_strict_int(
                body.get("warn_ms", 1800),
                "warn_ms",
                min_value=0,
                max_value=600000,
            )
            delay_ms = parse_strict_int(
                body.get("delay_ms", 0),
                "delay_ms",
                min_value=0,
                max_value=10000,
            )
        except ValueError as exc:
            return 400, {"error": str(exc)}

        human_color = str(body.get("human_color") or "BLACK").upper()
        if human_color not in ("BLACK", "WHITE"):
            return 400, {"error": "human_color must be 'BLACK' or 'WHITE'."}

        adaptive = bool(body.get("adaptive", False)) and mode == "human_vs_bot"
        bot_strength: Optional[int] = None
        bot_rating: Optional[int] = None

        bot_a: Optional[BotConfig] = None
        bot_b: Optional[BotConfig] = None
        if is_local_mode:
            try:
                bot_a = parse_bot_config(body.get("bot_a"), "BotA")
                bot_b = parse_bot_config(body.get("bot_b") or body.get("bot"), "BotB")
            except ValueError as exc:
                return 400, {"error": str(exc)}

            # Auto-pick first discovered local bot for human_vs_bot if none passed
            if mode == "human_vs_bot" and bot_b is None and bot_a is None:
                discovered = discover_local_bots(self.repo_root)
                if discovered["executables"]:
                    bot_b = BotConfig(
                        executable=discovered["executables"][0]["path"],
                        args=("--debug",),
                        name="LocalBot",
                    )

            if adaptive and bot_b is not None:
                st_info = self.get_adaptive_state()
                bot_strength = int(st_info["strength"])
                bot_rating = int(st_info["elo"])
                # Strip any existing --level / --strength flags and inject adaptive --strength.
                cleaned_args: list[str] = []
                i = 0
                raw_args = list(bot_b.args)
                while i < len(raw_args):
                    tok = raw_args[i]
                    if tok in ("--level", "--strength"):
                        i += 2
                        continue
                    if tok.startswith("--level=") or tok.startswith("--strength="):
                        i += 1
                        continue
                    cleaned_args.append(tok)
                    i += 1
                cleaned_args = ["--strength", str(bot_strength), *cleaned_args]
                bot_b = BotConfig(
                    executable=bot_b.executable,
                    args=tuple(cleaned_args),
                    name=f"적응형 봇 (레이팅 {bot_rating})",
                )

            bot_a, err_a = self._validate_local_bot(bot_a)
            if err_a is not None:
                return 403, {"error": err_a}
            bot_b, err_b = self._validate_local_bot(bot_b)
            if err_b is not None:
                return 403, {"error": err_b}

        raw_initial = body.get("initial_moves")
        initial_moves: list[tuple[int, int]] = []
        if raw_initial:
            if not isinstance(raw_initial, list):
                return 400, {"error": "initial_moves must be a list of [row, col]."}
            for item in raw_initial:
                if not isinstance(item, (list, tuple)) or len(item) != 2:
                    return 400, {"error": f"Invalid initial move: {item!r}"}
                try:
                    r = parse_strict_int(item[0], "row")
                    c = parse_strict_int(item[1], "col")
                except ValueError as exc:
                    return 400, {"error": f"Invalid initial move coordinate: {exc}"}
                if not in_bounds(r, c):
                    return 400, {"error": f"Initial move out of bounds: ({r}, {c})"}
                initial_moves.append((r, c))

        with self._lock:
            code = self._generate_code()
            try:
                room = MatchRoom(
                    code=code,
                    mode=mode,
                    games=games,
                    swap_colors=swap_colors,
                    opening_mode=opening_mode,
                    time_limit_ms=time_limit_ms,
                    warn_ms=warn_ms,
                    delay_ms=delay_ms,
                    human_color=human_color,
                    bot_a=bot_a,
                    bot_b=bot_b,
                    initial_moves=initial_moves,
                    adaptive=adaptive,
                    bot_strength=bot_strength,
                    bot_rating=bot_rating,
                    on_human_game_finished=(self.record_adaptive_result if adaptive else None),
                )
            except ValueError as exc:
                return 400, {"error": str(exc)}
            self._rooms[code] = room

        return 201, {"code": code, "room": room.snapshot()}

    def cleanup_expired_rooms(self, now: Optional[float] = None) -> list[str]:
        """Stop and remove rooms that have been inactive for >= room_idle_timeout_s."""
        if self.room_idle_timeout_s <= 0.0:
            return []
        cur = time.monotonic() if now is None else now
        expired_items: list[tuple[str, MatchRoom]] = []
        with self._lock:
            for code, room in list(self._rooms.items()):
                if (cur - room.last_activity) >= self.room_idle_timeout_s:
                    expired_items.append((code, room))
                    del self._rooms[code]
        for _code, room in expired_items:
            try:
                room.stop()
            except Exception:
                pass
        return [code for code, _ in expired_items]

    def get_room(self, code: str, *, touch: bool = True) -> Optional[MatchRoom]:
        self.cleanup_expired_rooms()
        with self._lock:
            room = self._rooms.get(code.strip().upper())
            if room is not None and touch:
                room.touch()
            return room

    def branch_human(
        self,
        source_code: str,
        body: dict[str, Any],
        *,
        is_local_client: bool = True,
    ) -> tuple[int, dict[str, Any]]:
        if self.remote_only:
            return 403, {"error": "Local bot modes are disabled when running with --remote-only."}
        if not is_local_client:
            return 403, {
                "error": "Local bot execution is only permitted from direct loopback (localhost) clients."
            }

        src = self.get_room(source_code)
        if src is None:
            return 404, {"error": f"Room {source_code!r} not found."}

        with src._lock:
            game_index = body.get("game_index")
            target_moves: Optional[list[TurnRecord]] = None

            if game_index is not None:
                try:
                    gi = parse_strict_int(game_index, "game_index", min_value=1)
                except ValueError as exc:
                    return 400, {"error": str(exc)}
                for g in src.games:
                    if g.game_index == gi:
                        target_moves = g.moves
                        break
                if target_moves is None and src.current_game is not None and src.current_game.game_index == gi:
                    target_moves = src.current_game.moves
            else:
                if src.current_game is not None:
                    target_moves = src.current_game.moves
                elif src.games:
                    target_moves = src.games[-1].moves

            if target_moves is None:
                return 404, {"error": "Requested game not found in room."}

            # Keep only actual board moves (row >= 0, col >= 0)
            valid_coords = [(m.row, m.col) for m in target_moves if m.row >= 0 and m.col >= 0]
            raw_ply = body.get("ply", len(valid_coords))
            try:
                ply = parse_strict_int(raw_ply, "ply", min_value=0)
            except ValueError as exc:
                return 400, {"error": str(exc)}
            ply = max(0, min(len(valid_coords), ply))

            # Replay up to ply and stop before any winning/forbidden terminal move
            test_board = RenjuBoard()
            prefix_coords: list[tuple[int, int]] = []
            for r, c in valid_coords[:ply]:
                res = test_board.play(r, c)
                if res.outcome != MoveOutcome.ONGOING:
                    break
                prefix_coords.append((r, c))

            # Default human_color to the side to move at this ply
            req_human_color = body.get("human_color")
            if req_human_color and str(req_human_color).upper() in ("BLACK", "WHITE"):
                human_color = str(req_human_color).upper()
            else:
                human_color = test_board.next_stone.label

            # Choose bot config: explicit body["bot"], else source room's local bot, else discovered
            try:
                bot_cfg = parse_bot_config(body.get("bot"), "LocalBot")
            except ValueError as exc:
                return 400, {"error": str(exc)}
            if bot_cfg is None:
                bot_cfg = src.slots["B"].bot_config or src.slots["A"].bot_config

            try:
                time_limit_ms = parse_strict_int(
                    body.get("time_limit_ms", src.time_limit_ms),
                    "time_limit_ms",
                    min_value=0,
                    max_value=600000,
                )
                warn_ms = parse_strict_int(
                    body.get("warn_ms", src.warn_ms),
                    "warn_ms",
                    min_value=0,
                    max_value=600000,
                )
            except ValueError as exc:
                return 400, {"error": str(exc)}

        create_payload: dict[str, Any] = {
            "mode": "human_vs_bot",
            "games": 1,
            "swap_colors": False,
            "opening_mode": "none",
            "time_limit_ms": time_limit_ms,
            "warn_ms": warn_ms,
            "human_color": human_color,
            "initial_moves": [[r, c] for r, c in prefix_coords],
        }
        if bot_cfg is not None:
            create_payload["bot_b"] = {
                "executable": bot_cfg.executable,
                "args": list(bot_cfg.args),
                "name": bot_cfg.name,
            }

        status, created = self.create_room(create_payload, is_local_client=is_local_client)
        if status >= 400:
            return status, created

        new_room = self.get_room(created["code"])
        assert new_room is not None
        # Auto-start the branched human_vs_bot room if a bot is configured
        if new_room.slots["B"].bot_config is not None:
            st, snap = new_room.start()
            if st == 200:
                return 201, {"code": new_room.code, "room": snap}
        return 201, {"code": new_room.code, "room": new_room.snapshot()}

    def shutdown_all(self) -> None:
        with self._lock:
            rooms = list(self._rooms.values())
        for room in rooms:
            try:
                room.stop()
            except Exception:
                pass


_BRIDGE_ROOM_CODE_RE = re.compile(r"^[A-Z0-9]{4,6}$")


class EmbeddedBridgeManager:
    """Manages an in-process RemoteBridge thread inside the local/launcher server.

    Runs entirely inside the current process (no Python subprocesses), allowing
    packaged executables (Omok.exe) to join remote match rooms directly via HTTP API.
    """

    def __init__(self, room_manager: RoomManager) -> None:
        self.room_manager = room_manager
        self._lock = threading.RLock()
        self._bridge: Optional[RemoteBridge] = None
        self._thread: Optional[threading.Thread] = None
        self._exit_code: Optional[int] = None
        self._started_at: Optional[float] = None
        self._bot_executable: str = ""
        self._bot_args: list[str] = []

    def _is_running_locked(self) -> bool:
        return self._thread is not None and self._thread.is_alive()

    def status(self) -> dict[str, Any]:
        with self._lock:
            running = self._is_running_locked()
            bridge = self._bridge
            exit_code = self._exit_code
            started_at = self._started_at
            bot_executable = self._bot_executable
            bot_args = list(self._bot_args)

        if bridge is None:
            return {
                "running": False,
                "status": "idle",
                "status_label": STATUS_LABELS["idle"],
                "message": "원격 방에 연결되어 있지 않습니다.",
                "server_url": "",
                "room_code": "",
                "slot": "",
                "bot_name": "",
                "bot_executable": "",
                "bot_args": [],
                "game_index": 0,
                "my_color": "",
                "moves_played": 0,
                "last_error": "",
                "exit_code": None,
                "started_at": None,
            }

        snap = bridge.status_snapshot()
        snap["running"] = running
        snap["bot_executable"] = bot_executable
        snap["bot_args"] = bot_args
        snap["exit_code"] = exit_code
        snap["started_at"] = round(started_at, 2) if started_at is not None else None
        return snap

    def start(
        self,
        body: dict[str, Any],
        *,
        is_local_client: bool = True,
    ) -> tuple[int, dict[str, Any]]:
        if self.room_manager.remote_only or not is_local_client:
            return 403, {"error": "로컬 실행 모드에서만 원격 참가 브리지를 사용할 수 있습니다."}

        server_url = str(body.get("server_url") or body.get("server") or "").strip()
        parsed = urllib.parse.urlsplit(server_url)
        if parsed.scheme not in ("http", "https") or not parsed.netloc:
            return 400, {"error": "원격 서버 주소는 http:// 또는 https:// 로 시작해야 합니다."}

        room_code = str(body.get("room_code") or body.get("room") or "").strip().upper()
        if not _BRIDGE_ROOM_CODE_RE.match(room_code):
            return 400, {"error": "방 코드는 영문/숫자 4~6자입니다."}

        raw_slot = body.get("slot")
        preferred_slot: Optional[str] = None
        if raw_slot is not None and str(raw_slot).strip():
            slot_str = str(raw_slot).strip().upper()
            if slot_str not in ("A", "B"):
                return 400, {"error": "슬롯은 'A' 또는 'B'만 지정할 수 있습니다."}
            preferred_slot = slot_str

        # Build bot payload from either nested `bot` object or top-level convenience fields.
        raw_bot = body.get("bot")
        if raw_bot is not None and not isinstance(raw_bot, dict):
            return 400, {"error": "bot 필드는 JSON 객체여야 합니다."}
        bot_spec: dict[str, Any] = dict(raw_bot) if isinstance(raw_bot, dict) else {}

        for key in ("executable", "strategy", "args", "debug", "name", "level"):
            if key not in bot_spec and key in body and body[key] is not None:
                bot_spec[key] = body[key]

        if "level" in bot_spec and bot_spec["level"] not in (None, ""):
            try:
                lvl = parse_strict_int(bot_spec["level"], "level", min_value=1, max_value=5)
            except ValueError:
                return 400, {"error": "레벨(level)은 1~5 사이의 정수여야 합니다."}
            if not str(bot_spec.get("strategy") or "").strip():
                bot_spec["strategy"] = f"level:{lvl}"

        if not str(bot_spec.get("executable") or "").strip():
            discovered = self.room_manager.list_local_bots()
            exes = discovered.get("executables") or []
            if not exes:
                return 400, {"error": "사용할 수 있는 내장 봇 실행 파일(omok_bot.exe)을 찾을 수 없습니다."}
            bot_spec["executable"] = str(exes[0]["path"])
            if "debug" not in bot_spec:
                bot_spec["debug"] = True

        try:
            bot_cfg = parse_bot_config(bot_spec, "OmokBot")
        except ValueError as exc:
            return 400, {"error": f"봇 인자 형식이 올바르지 않습니다: {exc}"}

        validated_cfg, val_err = self.room_manager._validate_local_bot(bot_cfg)
        if val_err is not None or validated_cfg is None:
            return 403, {"error": val_err or "허용되지 않은 봇 실행 파일입니다."}

        explicit_name = str(body.get("name") or "").strip()[:64]
        bot_name = explicit_name or validated_cfg.display_name[:64]

        opening_flag = bool(body.get("opening_flag", True))
        exit_after_match = bool(body.get("exit_after_match", False))

        with self._lock:
            if self._is_running_locked():
                return 409, {
                    "error": "이미 원격 방에 참가 중입니다. 먼저 중지해 주세요.",
                    "bridge": self.status(),
                }

            bridge = RemoteBridge(
                server_url=server_url,
                room_code=room_code,
                bot_executable=validated_cfg.executable,
                bot_args=list(validated_cfg.args),
                bot_name=bot_name,
                preferred_slot=preferred_slot,
                use_opening_flag=opening_flag,
                poll_timeout_s=10.0,
                poll_hold_s=2.0,
                max_join_retries=3,
                quiet=True,
                exit_after_match=exit_after_match,
            )
            bridge._set_status("connecting", f"방 {room_code}에 연결 중...")

            self._bridge = bridge
            self._exit_code = None
            self._started_at = time.time()
            self._bot_executable = validated_cfg.executable
            self._bot_args = list(validated_cfg.args)

            def _worker() -> None:
                rc = bridge.run()
                with self._lock:
                    if self._bridge is bridge:
                        self._exit_code = rc

            thread = threading.Thread(
                target=_worker,
                name=f"embedded-bridge-{room_code}",
                daemon=True,
            )
            self._thread = thread
            thread.start()

        return 200, self.status()

    def stop(self, *, is_local_client: bool = True) -> tuple[int, dict[str, Any]]:
        if self.room_manager.remote_only or not is_local_client:
            return 403, {"error": "로컬 실행 모드에서만 원격 참가 브리지를 제어할 수 있습니다."}

        with self._lock:
            bridge = self._bridge
            thread = self._thread

        if bridge is not None:
            bridge.stop()
        if thread is not None and thread.is_alive():
            thread.join(timeout=3.0)

        return 200, self.status()

    def shutdown(self) -> None:
        with self._lock:
            bridge = self._bridge
            thread = self._thread
        if bridge is not None:
            try:
                bridge.stop()
            except Exception:
                pass
        if thread is not None and thread.is_alive():
            thread.join(timeout=3.0)
