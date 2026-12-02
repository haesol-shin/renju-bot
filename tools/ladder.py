#!/usr/bin/env python3
"""Strength-to-Elo calibration ladder for omok_bot (--strength 0..100).

Runs adjacent-pair matches across s in {0, step, ..., 100} reusing tools.arena.run_match
with `--threads 1 --no-ponder` (no external node cap: strength itself controls budget),
accumulates Elo differences into `tools/ladder_ratings.json`, and selects 5 equally-spaced
difficulty levels anchored at s=0 and s=100.
"""

from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
import sys
import time
from typing import Any, Optional, Sequence

_TOOLS_DIR = Path(__file__).resolve().parent
_REPO_ROOT = _TOOLS_DIR.parent
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tools.arena import (
    DEFAULT_OPENINGS_FILE,
    BotConfig,
    run_match,
    score_to_elo,
)

DEFAULT_BOT_PATH = str(_REPO_ROOT / "build" / "release" / "omok_bot.exe")
DEFAULT_OUT_PATH = str(_TOOLS_DIR / "ladder_ratings.json")


def _monotone_points(points: Sequence[dict[str, Any]]) -> list[tuple[int, float]]:
    """Sort by strength and enforce non-decreasing Elo (prefix max) for clean interpolation."""
    ordered = sorted(
        ((int(p["strength"]), float(p["elo"])) for p in points),
        key=lambda kv: kv[0],
    )
    if not ordered:
        return [(0, 0.0), (100, 1600.0)]
    mono: list[tuple[int, float]] = []
    running = ordered[0][1]
    for s, elo in ordered:
        if elo > running:
            running = elo
        mono.append((s, running))
    return mono


def interpolate_elo_for_strength(points: Sequence[dict[str, Any]], strength: int) -> int:
    """Piecewise-linear interpolation from strength (0..100) to relative Elo."""
    mono = _monotone_points(points)
    s = max(0, min(100, int(strength)))
    if s <= mono[0][0]:
        return int(round(mono[0][1]))
    if s >= mono[-1][0]:
        return int(round(mono[-1][1]))
    for i in range(len(mono) - 1):
        s0, e0 = mono[i]
        s1, e1 = mono[i + 1]
        if s0 <= s <= s1:
            if s1 == s0:
                return int(round(e1))
            t = (s - s0) / float(s1 - s0)
            return int(round(e0 + t * (e1 - e0)))
    return int(round(mono[-1][1]))


def interpolate_strength_for_elo(points: Sequence[dict[str, Any]], target_elo: float) -> int:
    """Piecewise-linear inverse interpolation from relative Elo to strength (0..100)."""
    mono = _monotone_points(points)
    elo = float(target_elo)
    if elo <= mono[0][1]:
        return mono[0][0]
    if elo >= mono[-1][1]:
        return mono[-1][0]
    for i in range(len(mono) - 1):
        s0, e0 = mono[i]
        s1, e1 = mono[i + 1]
        if e0 <= elo <= e1:
            if e1 <= e0:
                continue
            t = (elo - e0) / (e1 - e0)
            return max(0, min(100, int(round(s0 + t * (s1 - s0)))))
    return mono[-1][0]


def select_equal_spaced_levels(
    points: Sequence[dict[str, Any]],
    count: int = 5,
) -> list[dict[str, Any]]:
    """Select `count` levels equally spaced in Elo between s=0 and s=100."""
    mono = _monotone_points(points)
    min_elo = mono[0][1]
    max_elo = mono[-1][1]
    if count <= 1:
        return [{"level": 1, "strength": 100, "elo": int(round(max_elo))}]

    levels: list[dict[str, Any]] = []
    prev_s = -1
    for idx in range(count):
        if idx == 0:
            s = 0
            target_elo = min_elo
        elif idx == count - 1:
            s = 100
            target_elo = max_elo
        else:
            frac = idx / float(count - 1)
            target_elo = min_elo + frac * (max_elo - min_elo)
            s = interpolate_strength_for_elo(points, target_elo)
            # Keep strictly increasing strength values across levels.
            min_allowed = prev_s + 1
            max_allowed = 100 - (count - 1 - idx)
            s = max(min_allowed, min(max_allowed, s))
        prev_s = s
        levels.append(
            {
                "level": idx + 1,
                "strength": int(s),
                "elo": interpolate_elo_for_strength(points, s),
                "target_elo": int(round(target_elo)),
            }
        )
    return levels


def _compute_pair_delta_elo(wins: int, losses: int, draws: int, raw_penta_elo: Optional[float]) -> tuple[float, bool]:
    """Compute finite Elo difference for high vs low, using Laplace smoothing on sweeps."""
    total = wins + losses + draws
    if total <= 0:
        return 0.0, False
    if raw_penta_elo is not None and math.isfinite(raw_penta_elo):
        return float(raw_penta_elo), False
    score = (wins + 0.5 * draws) / float(total)
    if 0.0 < score < 1.0:
        return float(score_to_elo(score)), False
    # Laplace smoothing prevents +/-inf on 100% sweeps in small smoke runs.
    smoothed = (wins + 0.5 * draws + 0.5) / float(total + 1.0)
    return float(score_to_elo(smoothed)), True


def run_ladder(
    bot_path: str = DEFAULT_BOT_PATH,
    games_per_pair: int = 200,
    step: int = 10,
    workers: Optional[int] = None,
    openings_file: str = DEFAULT_OPENINGS_FILE,
    time_limit_ms: int = 2000,
    anchor_elo: float = 0.0,
    out_path: Optional[str] = DEFAULT_OUT_PATH,
    quiet: bool = False,
) -> dict[str, Any]:
    """Run adjacent strength pairs and build the cumulative Elo ladder."""
    strengths = list(range(0, 100, max(1, int(step))))
    if not strengths or strengths[-1] != 100:
        strengths.append(100)
    worker_count = max(1, int(workers) if workers is not None else max(1, (os.cpu_count() or 2) - 1))

    cumulative_elo = float(anchor_elo)
    points: list[dict[str, Any]] = [{"strength": strengths[0], "elo": round(cumulative_elo, 1)}]
    pairs: list[dict[str, Any]] = []
    t0 = time.perf_counter()

    for s_low, s_high in zip(strengths[:-1], strengths[1:]):
        bot_high = BotConfig(
            executable=bot_path,
            args=("--strength", str(s_high), "--threads", "1", "--no-ponder"),
            name=f"s{s_high}",
        )
        bot_low = BotConfig(
            executable=bot_path,
            args=("--strength", str(s_low), "--threads", "1", "--no-ponder"),
            name=f"s{s_low}",
        )
        pair_t0 = time.perf_counter()
        report = run_match(
            bot_a=bot_high,
            bot_b=bot_low,
            num_games=games_per_pair,
            swap=True,
            opening_mode="file",
            openings_file=openings_file,
            time_limit_ms=time_limit_ms,
            warn_ms=1800,
            workers=worker_count,
            quiet=True,
        )
        pair_elapsed = time.perf_counter() - pair_t0
        penta = report.pentanomial
        raw_elo = penta.elo if penta is not None else None
        delta_elo, smoothed = _compute_pair_delta_elo(
            report.bot_a.wins, report.bot_a.losses, report.bot_a.draws, raw_elo
        )
        cumulative_elo += delta_elo
        points.append({"strength": s_high, "elo": round(cumulative_elo, 1)})

        pair_rec = {
            "low": s_low,
            "high": s_high,
            "games": len(report.games),
            "wins": report.bot_a.wins,
            "losses": report.bot_a.losses,
            "draws": report.bot_a.draws,
            "score_rate": round(report.bot_a.score_rate, 2),
            "delta_elo": round(delta_elo, 1),
            "cumulative_elo": round(cumulative_elo, 1),
            "smoothed": smoothed,
            "los": round(penta.los, 4) if penta is not None else None,
            "avg_time_ms_high": round(report.bot_a.avg_time_ms, 1),
            "avg_time_ms_low": round(report.bot_b.avg_time_ms, 1),
            "max_time_ms_high": round(report.bot_a.max_time_ms, 1),
            "timeouts": report.bot_a.timeouts + report.bot_b.timeouts,
            "elapsed_s": round(pair_elapsed, 2),
        }
        pairs.append(pair_rec)
        if not quiet:
            print(
                f"[ladder] s{s_high:3d} vs s{s_low:3d}: "
                f"{report.bot_a.wins}-{report.bot_a.losses}-{report.bot_a.draws} "
                f"({report.bot_a.score_rate:5.1f}%) "
                f"dElo={delta_elo:+6.1f} -> Elo={cumulative_elo:7.1f} "
                f"({pair_elapsed:.1f}s)",
                flush=True,
            )

    recommended = select_equal_spaced_levels(points, count=5)
    payload: dict[str, Any] = {
        "bot": bot_path,
        "games_per_pair": int(games_per_pair),
        "step": int(step),
        "workers": worker_count,
        "anchor_elo": float(anchor_elo),
        "elapsed_s": round(time.perf_counter() - t0, 2),
        "points": points,
        "pairs": pairs,
        "recommended_levels": recommended,
    }

    if out_path:
        dest = Path(out_path)
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(json.dumps(payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    return payload


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Measure Elo ladder across --strength 0..100 adjacent pairs."
    )
    parser.add_argument("--bot", default=DEFAULT_BOT_PATH, help="Path to omok_bot executable")
    parser.add_argument(
        "--games", type=int, default=200, help="Games per adjacent pair (default: 200)"
    )
    parser.add_argument("--step", type=int, default=10, help="Strength step size (default: 10)")
    parser.add_argument(
        "--workers",
        type=int,
        default=max(1, (os.cpu_count() or 2) - 1),
        help="Parallel match workers (default: cpu_count - 1)",
    )
    parser.add_argument(
        "--openings-file",
        default=DEFAULT_OPENINGS_FILE,
        help="Opening suite file path",
    )
    parser.add_argument(
        "--time-limit-ms", type=int, default=2000, help="Per-turn wall-clock limit ms"
    )
    parser.add_argument(
        "--anchor-elo", type=float, default=0.0, help="Relative Elo assigned to s=0 (default: 0)"
    )
    parser.add_argument(
        "--out", default=DEFAULT_OUT_PATH, help="Output JSON path (default: tools/ladder_ratings.json)"
    )
    parser.add_argument("--quiet", action="store_true", help="Suppress progress output")
    ns = parser.parse_args(argv)

    if not Path(ns.bot).is_file():
        print(f"ERROR: bot executable not found: {ns.bot}", file=sys.stderr)
        return 1

    payload = run_ladder(
        bot_path=ns.bot,
        games_per_pair=ns.games,
        step=ns.step,
        workers=ns.workers,
        openings_file=ns.openings_file,
        time_limit_ms=ns.time_limit_ms,
        anchor_elo=ns.anchor_elo,
        out_path=ns.out,
        quiet=ns.quiet,
    )
    if not ns.quiet:
        print(f"[ladder] Wrote {ns.out} ({payload['elapsed_s']:.1f}s)")
        for lv in payload["recommended_levels"]:
            print(f"  Lv.{lv['level']}: strength={lv['strength']:3d}, elo={lv['elo']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
