"""Summarize arena shards of "our engine vs Rapfi" as one Markdown table row.

A measurement only: no SPRT verdict. Shards that are missing or malformed are
listed and skipped, so a partly failed run still reports what finished.

    python tools/rapfi_report.py --rapfi-ms 100 shard-0.jsonl shard-1.jsonl
"""

from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import sys
from typing import Optional

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tools import arena  # noqa: E402
from tools.sprt_merge import _read_games  # noqa: E402

ABNORMAL = ("TIMEOUT", "CRASH", "INVALID_MOVE", "FORBIDDEN_BLACK")
HEADER = ("| Rapfi ms | games | W-L-D (ours) | score | Elo (95% CI) | timeouts | crashes | invalid | forbidden |\n"
          "|---|---|---|---|---|---|---|---|---|")


def summarize(paths: list[Path]) -> dict:
    """Pool pentanomial pairs per shard (ours is Bot A); count results and abnormal endings."""
    counts = [0] * 5
    results = Counter()
    reasons = Counter()
    skipped: list[str] = []
    for path in paths:
        try:
            games = _read_games(path)
        except (OSError, ValueError) as exc:
            skipped.append(f"{path.name}: {exc}")
            continue
        for game in games:
            results["W" if game.winner == "A" else "L" if game.winner == "B" else "D"] += 1
        for line in path.read_text(encoding="utf-8").splitlines():
            if line.strip():
                reasons[json.loads(line).get("reason")] += 1
        penta = arena.compute_pentanomial(games)
        if penta is not None:
            for index, count in enumerate(penta.counts):
                counts[index] += count
    return {"results": results, "reasons": reasons, "skipped": skipped,
            "penta": arena.compute_pentanomial_from_counts(*counts)}


def format_row(rapfi_ms: int, summary: dict) -> str:
    results, reasons, penta = summary["results"], summary["reasons"], summary["penta"]
    games = sum(results.values())
    score = f"{(results['W'] + 0.5 * results['D']) / games * 100:.1f}%" if games else "n/a"
    elo = arena._fmt_elo_ci(penta) if penta else "n/a"
    return (f"| {rapfi_ms} | {games} | {results['W']}-{results['L']}-{results['D']} | {score} | {elo} | "
            f"{reasons['TIMEOUT']} | {reasons['CRASH']} | {reasons['INVALID_MOVE']} | {reasons['FORBIDDEN_BLACK']} |")


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rapfi-ms", type=int, required=True)
    parser.add_argument("shards", nargs="*", type=Path)
    parser.add_argument("--header", action="store_true", help="print the table header first")
    args = parser.parse_args(argv)
    summary = summarize(args.shards)
    if args.header:
        print(HEADER)
    print(format_row(args.rapfi_ms, summary))
    for note in summary["skipped"]:
        print(f"\n> skipped shard {note}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
