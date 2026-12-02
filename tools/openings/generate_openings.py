"""Balanced 4-8 ply RIF Renju opening book generator.

Generates thousands of legal, non-tactical, balanced 4..8-move openings starting
from the 26 canonical RIF 3-move openings (OPENING_SUITE_26) by appending
random central moves, filtering out forbidden moves, immediate wins, and
positions containing any four, and evaluating each candidate with the C++
omok_bot engine to keep only balanced positions (`|score| <= SCORE_THRESHOLD`).

Usage:
    python tools/openings/generate_openings.py \\
        --bot build/release/omok_bot.exe \\
        --target 2000 \\
        --out tools/openings/balanced.txt
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import random
import subprocess
import sys
import time
from typing import Optional

# Ensure repo root is importable when invoked as a script.
_REPO_ROOT = Path(__file__).resolve().parents[2]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tools.renju_referee import (
    BOARD_SIZE,
    OPENING_SUITE_26,
    MoveOutcome,
    RenjuBoard,
    Stone,
    is_five_exact,
    is_five_or_more,
)

# --- Tunable constants ---
SCORE_THRESHOLD: int = 1200  # Max |score| (side-to-move eval) to accept as balanced.
MIN_OPENING_MOVES: int = 4
MAX_OPENING_MOVES: int = 8
CENTRAL_MIN: int = 4  # Inclusive central box [4..10] x [4..10] around Tengen (7, 7)
CENTRAL_MAX: int = 10
MAX_STONE_DIST: int = 2  # Chebyshev distance to at least one existing stone
DEFAULT_BOT_TIME_MS: int = 100
DEFAULT_TARGET_COUNT: int = 2000
DEFAULT_SEED: int = 20261202
DEFAULT_OUT_PATH: Path = Path(__file__).resolve().parent / "balanced.txt"


def has_any_four_or_immediate_win(board: RenjuBoard) -> bool:
    """Return True if either side has a 4 (open/closed/broken) or immediate winning move.

    A position has a 4 (or immediate winning move) for Black iff there exists an
    empty cell that completes an exact 5-in-a-row for Black, and for White iff
    there exists an empty cell that completes >= 5-in-a-row for White.
    """
    grid = board.grid
    if not board.moves:
        return False

    # Only empty cells within Chebyshev distance 4 of any stone can complete a 5.
    min_r = max(0, min(r for r, _, _ in board.moves) - 4)
    max_r = min(BOARD_SIZE - 1, max(r for r, _, _ in board.moves) + 4)
    min_c = max(0, min(c for _, c, _ in board.moves) - 4)
    max_c = min(BOARD_SIZE - 1, max(c for _, c, _ in board.moves) + 4)

    for r in range(min_r, max_r + 1):
        row = grid[r]
        for c in range(min_c, max_c + 1):
            if row[c] != Stone.EMPTY:
                continue
            row[c] = int(Stone.BLACK)
            black_five = is_five_exact(grid, r, c, Stone.BLACK)
            row[c] = int(Stone.WHITE)
            white_five = is_five_or_more(grid, r, c, Stone.WHITE)
            row[c] = int(Stone.EMPTY)
            if black_five or white_five:
                return True
    return False


def transform_point(r: int, c: int, sym: int) -> tuple[int, int]:
    """Apply one of the 8 dihedral symmetries of the 15x15 board."""
    dr, dc = r - 7, c - 7
    if sym & 4:
        dr, dc = dc, dr
    if sym & 2:
        dr = -dr
    if sym & 1:
        dc = -dc
    return (7 + dr, 7 + dc)


def _symmetry_key(
    moves: tuple[tuple[int, int], ...], sym: int,
) -> tuple[tuple[tuple[int, int], ...], tuple[tuple[int, int], ...], int]:
    blacks = [m for i, m in enumerate(moves) if i % 2 == 0]
    whites = [m for i, m in enumerate(moves) if i % 2 == 1]
    tb = tuple(sorted(transform_point(r, c, sym) for r, c in blacks))
    tw = tuple(sorted(transform_point(r, c, sym) for r, c in whites))
    return (tb, tw, len(moves) % 2)


def canonical_symmetry(moves: tuple[tuple[int, int], ...]) -> int:
    """Return the symmetry index whose transform gives the canonical key of `moves`."""
    return min(range(8), key=lambda sym: (_symmetry_key(moves, sym), sym))


def canonical_position_key(
    moves: tuple[tuple[int, int], ...],
) -> tuple[tuple[tuple[int, int], ...], tuple[tuple[int, int], ...], int]:
    """Return a dihedral-symmetry-canonical key for the board state after `moves`."""
    return _symmetry_key(moves, canonical_symmetry(moves))


def _central_neighbors(board: RenjuBoard) -> list[tuple[int, int]]:
    """Return empty cells in [CENTRAL_MIN..CENTRAL_MAX]^2 within MAX_STONE_DIST of a stone."""
    candidates: list[tuple[int, int]] = []
    stones = [(r, c) for r, c, _ in board.moves]
    for r in range(CENTRAL_MIN, CENTRAL_MAX + 1):
        for c in range(CENTRAL_MIN, CENTRAL_MAX + 1):
            if board.grid[r][c] != Stone.EMPTY:
                continue
            if any(max(abs(r - sr), abs(c - sc)) <= MAX_STONE_DIST for sr, sc in stones):
                candidates.append((r, c))
    return candidates


def sample_candidate_opening(
    rng: random.Random,
    base_index: int,
    target_len: int,
) -> Optional[tuple[tuple[int, int], ...]]:
    """Sample one legal, non-four opening of length `target_len` from RIF26[base_index]."""
    base = OPENING_SUITE_26[base_index]
    board = RenjuBoard()
    board.apply_opening(base.moves)
    moves = list(base.moves)

    while len(moves) < target_len:
        cands = _central_neighbors(board)
        if not cands:
            return None
        rng.shuffle(cands)
        placed = False
        for r, c in cands:
            res = board.play(r, c)
            if res.outcome != MoveOutcome.ONGOING:
                # Forbidden move or immediate win: undo if placed, else just skip
                if res.outcome in (MoveOutcome.BLACK_WIN, MoveOutcome.WHITE_WIN, MoveOutcome.DRAW):
                    board.undo()
                continue
            if has_any_four_or_immediate_win(board):
                board.undo()
                continue
            moves.append((r, c))
            placed = True
            break
        if not placed:
            return None

    return tuple(moves)


def evaluate_opening(
    bot_exe: str,
    moves: tuple[tuple[int, int], ...],
    time_ms: int = DEFAULT_BOT_TIME_MS,
    timeout_s: float = 5.0,
) -> Optional[tuple[int, bool]]:
    """Evaluate `moves` with `bot_exe` and return (score, is_vcf), or None on failure."""
    opening_arg = ";".join(f"{r},{c}" for r, c in moves)
    role = "0" if (len(moves) % 2 == 0) else "1"
    cmd = [
        bot_exe,
        "--opening",
        opening_arg,
        "--time-ms",
        str(time_ms),
        "--soft-time-ms",
        str(time_ms),
        "--no-book",
        "--debug",
    ]
    try:
        proc = subprocess.run(
            cmd,
            input=role + "\n",
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout_s,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return None

    for line in reversed(proc.stderr.splitlines()):
        stripped = line.strip()
        if stripped.startswith("{") and stripped.endswith("}"):
            try:
                data = json.loads(stripped)
            except json.JSONDecodeError:
                continue
            if isinstance(data, dict) and "score" in data:
                score = int(data["score"])
                vcf = bool(data.get("vcf", False))
                return (score, vcf)
    return None


def generate_balanced_openings(
    bot_exe: str,
    target_count: int = DEFAULT_TARGET_COUNT,
    time_ms: int = DEFAULT_BOT_TIME_MS,
    score_threshold: int = SCORE_THRESHOLD,
    seed: int = DEFAULT_SEED,
    workers: int = 8,
    max_attempts: int = 0,
    quiet: bool = False,
) -> list[tuple[tuple[int, int], ...]]:
    """Generate `target_count` balanced, deduplicated 4..8-ply Renju openings."""
    rng = random.Random(seed)
    seen_keys: set[tuple[tuple[int, int], ...]] = set()
    accepted: list[tuple[tuple[int, int], ...]] = []
    lengths = list(range(MIN_OPENING_MOVES, MAX_OPENING_MOVES + 1))

    if max_attempts <= 0:
        max_attempts = max(target_count * 6, 500)

    t0 = time.perf_counter()
    evaluated = 0
    rejected_score = 0
    rejected_vcf = 0
    rejected_eval_err = 0
    batch_size = max(workers * 4, 32)
    slot_idx = 0

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, workers)) as pool:
        while len(accepted) < target_count and evaluated < max_attempts:
            needed = target_count - len(accepted)
            this_batch_target = min(batch_size, max(needed * 2, workers))
            batch: list[tuple[tuple[int, int], ...]] = []
            gen_tries = 0
            while len(batch) < this_batch_target and gen_tries < this_batch_target * 20:
                gen_tries += 1
                base_idx = slot_idx % len(OPENING_SUITE_26)
                target_len = lengths[(slot_idx // len(OPENING_SUITE_26)) % len(lengths)]
                slot_idx += 1
                cand = sample_candidate_opening(rng, base_idx, target_len)
                if cand is None:
                    continue
                key = canonical_position_key(cand)
                if key in seen_keys:
                    continue
                seen_keys.add(key)
                batch.append(cand)

            if not batch:
                break

            futs = [
                (cand, pool.submit(evaluate_opening, bot_exe, cand, time_ms))
                for cand in batch
            ]
            for cand, fut in futs:
                res = fut.result()
                evaluated += 1
                if res is None:
                    rejected_eval_err += 1
                    continue
                score, is_vcf = res
                if is_vcf:
                    rejected_vcf += 1
                    continue
                if abs(score) > score_threshold:
                    rejected_score += 1
                    continue
                if len(accepted) < target_count:
                    accepted.append(cand)

            if not quiet:
                elapsed = time.perf_counter() - t0
                rate = evaluated / elapsed if elapsed > 0 else 0.0
                print(
                    f"[gen] accepted={len(accepted)}/{target_count} "
                    f"eval={evaluated} (score_rej={rejected_score}, vcf_rej={rejected_vcf}, err={rejected_eval_err}) "
                    f"elapsed={elapsed:.1f}s ({rate:.1f}/s)",
                    flush=True,
                )

    return accepted


def write_openings_file(
    path: Path,
    openings: list[tuple[tuple[int, int], ...]],
    score_threshold: int,
    time_ms: int,
    seed: int,
) -> None:
    """Write openings to a plain text file (one `r,c;r,c;...` opening per line)."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="\n") as fh:
        fh.write(
            f"# Balanced RIF Renju 4-8 ply opening book "
            f"(count={len(openings)}, |score|<={score_threshold}, "
            f"time_ms={time_ms}, seed={seed})\n"
        )
        for moves in openings:
            fh.write(";".join(f"{r},{c}" for r, c in moves) + "\n")


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Generate balanced 4-8 ply RIF Renju openings."
    )
    parser.add_argument(
        "--bot",
        default=str(_REPO_ROOT / "build" / "release" / "omok_bot.exe"),
        help="Path to omok_bot executable for evaluation",
    )
    parser.add_argument(
        "--target",
        type=int,
        default=DEFAULT_TARGET_COUNT,
        help=f"Target number of balanced openings (default: {DEFAULT_TARGET_COUNT})",
    )
    parser.add_argument(
        "--time-ms",
        type=int,
        default=DEFAULT_BOT_TIME_MS,
        help=f"Evaluation time per opening in ms (default: {DEFAULT_BOT_TIME_MS})",
    )
    parser.add_argument(
        "--score-threshold",
        type=int,
        default=SCORE_THRESHOLD,
        help=f"Max |score| threshold (default: {SCORE_THRESHOLD})",
    )
    parser.add_argument(
        "--seed",
        type=int,
        default=DEFAULT_SEED,
        help=f"Random seed (default: {DEFAULT_SEED})",
    )
    parser.add_argument(
        "--workers",
        type=int,
        default=min(12, os.cpu_count() or 8),
        help="Parallel evaluation workers",
    )
    parser.add_argument(
        "--out",
        default=str(DEFAULT_OUT_PATH),
        help=f"Output text file path (default: {DEFAULT_OUT_PATH})",
    )
    parser.add_argument("--quiet", action="store_true", help="Suppress progress output")
    ns = parser.parse_args(argv)

    openings = generate_balanced_openings(
        bot_exe=ns.bot,
        target_count=ns.target,
        time_ms=ns.time_ms,
        score_threshold=ns.score_threshold,
        seed=ns.seed,
        workers=ns.workers,
        quiet=ns.quiet,
    )
    write_openings_file(
        Path(ns.out),
        openings,
        score_threshold=ns.score_threshold,
        time_ms=ns.time_ms,
        seed=ns.seed,
    )
    if not ns.quiet:
        print(f"Wrote {len(openings)} openings to {ns.out}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
