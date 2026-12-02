"""Merge fixed-size arena shards and evaluate test (Bot A) versus base (Bot B)."""

from __future__ import annotations

import argparse
from collections.abc import Sequence
from dataclasses import asdict
import json
import math
from pathlib import Path

try:
    from tools import arena
except ImportError:
    import arena  # type: ignore[no-redef]


def _read_games(path: Path) -> list[arena.GameRecord]:
    games = []
    with path.open(encoding="utf-8") as stream:
        for index, line in enumerate(stream, start=1):
            try:
                row = json.loads(line)
                if row["game_index"] != index:
                    raise ValueError(f"expected game_index {index}")
                black = row["black_side"]
                winner = row["winner"]
                if black not in ("A", "B") or winner not in ("A", "B", None):
                    raise ValueError("invalid black side or winner")
                games.append(arena.GameRecord(
                    game_index=index,
                    black_side=black,
                    white_side="B" if black == "A" else "A",
                    black_name="",
                    white_name="",
                    opening_name=row["opening_name"],
                    winner=winner,
                ))
            except (KeyError, TypeError, ValueError) as exc:
                raise ValueError(f"{path}:{index}: {exc}") from exc
    return games


def merge_shards(
    paths: Sequence[Path], config: arena.SprtConfig, *, games_per_shard: int | None = None,
) -> tuple[arena.PentanomialStats, arena.SprtResult]:
    """Pair games within each shard before pooling the pentanomial counts."""
    counts = [0] * 5
    for path in paths:
        games = _read_games(path)
        if games_per_shard is not None and len(games) != games_per_shard:
            raise ValueError(f"{path}: expected {games_per_shard} games, found {len(games)}")
        shard = arena.compute_pentanomial(games)
        if shard is None or shard.pairs * 2 != len(games):
            raise ValueError(f"{path}: expected complete color-swapped opening pairs")
        for index, count in enumerate(shard.counts):
            counts[index] += count

    penta = arena.compute_pentanomial_from_counts(*counts)
    if penta is None:
        raise ValueError("no game pairs to merge")
    return penta, arena.evaluate_sprt(penta, config)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("shards", nargs="+", type=Path, help="Arena JSONL shard files")
    parser.add_argument("--games-per-shard", type=int, help="Require this many games in each shard")
    parser.add_argument("--elo0", type=float, default=0.0)
    parser.add_argument("--elo1", type=float, default=10.0)
    parser.add_argument("--out", type=Path, required=True, help="Output summary JSON file")
    args = parser.parse_args()
    if not (math.isfinite(args.elo0) and math.isfinite(args.elo1) and args.elo0 < args.elo1):
        parser.error("require finite Elo bounds with --elo0 < --elo1")
    try:
        penta, sprt = merge_shards(
            args.shards, arena.SprtConfig(elo0=args.elo0, elo1=args.elo1),
            games_per_shard=args.games_per_shard,
        )
        penta_json = asdict(penta)
        for key in ("elo", "elo_low_95", "elo_high_95"):
            if math.isinf(penta_json[key]):
                penta_json[key] = "+inf" if penta_json[key] > 0 else "-inf"
        report = {
            "shards": len(args.shards),
            "games": 2 * penta.pairs,
            "pentanomial": penta_json,
            "sprt": asdict(sprt),
        }
        args.out.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    except (OSError, ValueError) as exc:
        parser.error(str(exc))

    print("## Distributed SPRT: test vs base")
    print()
    print(f"- **Games:** {report['games']} ({penta.pairs} pairs across {report['shards']} shards)")
    print(f"- **Pentanomial:** `LL={penta.ll}, LD={penta.ld}, WL/DD={penta.wl_dd}, WD={penta.wd}, WW={penta.ww}`")
    print(f"- **Elo:** `{arena._fmt_elo_ci(penta)}` | **LOS:** `{penta.los * 100.0:.1f}%`")
    print(f"- **SPRT** (`Elo0={sprt.elo0:.1f}`, `Elo1={sprt.elo1:.1f}`, "
          f"`alpha={sprt.alpha:.2f}`, `beta={sprt.beta:.2f}`): "
          f"`LLR={sprt.llr:+.2f}` in `[{sprt.lower_bound:+.2f}, {sprt.upper_bound:+.2f}]` "
          f"-> **{sprt.decision}**")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
