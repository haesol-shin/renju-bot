"""Mine lost games for the move that lost them and turn verified ones into puzzles.

Input: arena JSONL logs (local runs or Actions artifacts). For every game our bot
lost, the engine's `--analyze` mode finds the decisive mistake; a deeper re-analysis
must confirm it before it is written as a regression puzzle (tests/puzzles format).

Mined games are for regression puzzles and diagnosis only, never parameter fitting.

    python tools/mine_losses.py games.jsonl --side Ours \
        --bot build/release/omok_bot.exe --out loss-mining
"""

from __future__ import annotations

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import hashlib
from itertools import zip_longest
import json
from pathlib import Path
import re
import subprocess
import sys
from typing import Any, Callable, Optional

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tools.openings.generate_openings import (  # noqa: E402
    canonical_position_key,
    canonical_symmetry,
    transform_point,
)
from tools.review import review_move  # noqa: E402

BOARD = 15
MULTIPV = 8
OK_REASONS = ("FIVE_IN_A_ROW", "DRAW")
BUG_REASONS = ("TIMEOUT", "INVALID_MOVE", "CRASH", "FORBIDDEN_BLACK")
CLASSES = ("allowed_vcf", "allowed_vct", "missed_win", "forbidden", "lost_before_horizon", "eval_drift")
PHASES = ((0, 20, "ply 0-19"), (20, 40, "ply 20-39"), (40, 60, "ply 40-59"), (60, 10**9, "ply 60+"))
MATE_SCORE = 999000
MAX_SURVIVOR_TRIES = 3
PUZZLE_NAME_MAX = 25
PUZZLE_RUN_TIMEOUT_S = 3600

Move = tuple[int, int]
# analyzer(moves, ms=..., from_ply=..., side="B"|"W"|None) -> one engine row per analyzed ply
Analyzer = Callable[..., list[dict]]
PuzzleRunner = Callable[[Path], dict[str, bool]]


class AnalyzerError(RuntimeError):
    pass


# ---------------------------------------------------------------- engine access

def make_engine_analyzer(bot: str, threads: int = 1) -> Analyzer:
    def analyze(moves: list[Move], *, ms: int, from_ply: int = 0, side: Optional[str] = None) -> list[dict]:
        command = [bot, "--analyze", "--analyze-ms", str(ms), "--multipv", str(MULTIPV),
                   "--threads", str(threads), "--analyze-from", str(from_ply)]
        if side:
            command += ["--analyze-side", side]
        request = json.dumps({"moves": [list(m) for m in moves]}) + "\n"
        timeout = 60 + len(moves) * (ms * 7 / 1000.0 + 2.0)
        try:
            proc = subprocess.run(command, input=request, capture_output=True, text=True,
                                  encoding="utf-8", timeout=timeout)
        except (OSError, subprocess.SubprocessError) as exc:
            raise AnalyzerError(f"analyzer failed: {exc}") from None
        rows: list[dict] = []
        done = False
        for line in proc.stdout.splitlines():
            if not line.strip():
                continue
            row = json.loads(line)
            if row.get("done") is True:
                done = True
                break
            rows.append(row)
        if proc.returncode != 0 or not done:
            raise AnalyzerError(f"analyzer exit {proc.returncode}: {proc.stderr.strip()[:200]}")
        return rows
    return analyze


def make_puzzle_runner(runner: str) -> PuzzleRunner:
    line_re = re.compile(r"^(\S+)\s+(?:win|avoid|forbidden)\s+.*?\b(PASS|FIXED|KNOWN-FAIL|FAIL)\b")

    def run(directory: Path) -> dict[str, bool]:
        proc = subprocess.run([runner, "--dir", str(directory), "--nodes", "500000", "--threads", "1"],
                              capture_output=True, text=True, encoding="utf-8", timeout=PUZZLE_RUN_TIMEOUT_S)
        results = {}
        for line in proc.stdout.splitlines():
            match = line_re.match(line)
            if match:
                results[match.group(1)] = match.group(2) in ("PASS", "FIXED")
        return results
    return run


# ----------------------------------------------------------------- game loading

def iter_game_files(inputs: list[Path]) -> list[Path]:
    files: list[Path] = []
    for item in inputs:
        files.extend(sorted(item.rglob("*.jsonl")) if item.is_dir() else [item])
    return files


def load_games(files: list[Path]) -> list[tuple[str, dict]]:
    games = []
    for path in files:
        with path.open(encoding="utf-8") as stream:
            for line in stream:
                if line.strip():
                    games.append((path.name, json.loads(line)))
    return games


def sanitize(game: dict) -> Optional[tuple[list[Move], int]]:
    """Return (moves, opening_len) for a finished game, or None if it cannot be mined.

    Drops synthetic -1,-1 turns and the winner's final move (the game is over there).
    """
    moves: list[Move] = []
    opening = 0
    seen: set[Move] = set()
    for turn in game.get("moves", []):
        r, c = turn.get("row"), turn.get("col")
        if type(r) is not int or type(c) is not int or not (0 <= r < BOARD and 0 <= c < BOARD):
            continue
        if (r, c) in seen:
            return None
        seen.add((r, c))
        moves.append((r, c))
        if turn.get("is_opening"):
            opening = len(moves)
    if game.get("reason") == "FIVE_IN_A_ROW" and moves:
        moves.pop()
    return moves, min(opening, len(moves))


def safe_text(value: Any, limit: int = 40) -> str:
    return re.sub(r"[^A-Za-z0-9._ -]", "_", str(value))[:limit]


# ------------------------------------------------------------------ geometry

def position_key(moves: list[Move]) -> str:
    key = canonical_position_key(tuple(moves))
    return hashlib.sha1(repr(key).encode()).hexdigest()


def canonical_move(moves: list[Move], move: Move) -> Move:
    return transform_point(move[0], move[1], canonical_symmetry(tuple(moves)))


# --------------------------------------------------------------- game analysis

def analyze_game(analyzer: Analyzer, moves: list[Move], opening: int, loser: str, ms: int) -> list[dict]:
    rows = analyzer(moves, ms=ms, from_ply=opening, side=loser)
    reviewed = []
    for row in rows:
        ply = row.get("ply")
        if type(ply) is not int or not 0 <= ply < len(moves) or tuple(row.get("played", ())) != moves[ply]:
            raise AnalyzerError("analyzer rows do not match the game")
        reviewed.append(review_move(row))
    return reviewed


def find_candidate(reviewed: list[dict], moves: list[Move], opening: int, loser: str) -> dict:
    """Pick the decisive loser ply. Returns a candidate dict (never emitted when kind is eval_drift)."""
    proven = [r for r in reviewed if r.get("played_allows_forced_loss") or r.get("played_missed_forced_win")
              or r.get("forbidden")]
    for row in proven:
        if row["classification"] in ("forced_blunder", "miss") or row.get("forbidden"):
            if row.get("forbidden"):
                kind = "forbidden"
            elif row["classification"] == "miss":
                kind = "missed_win"
            else:
                kind = "allowed_" + ("vcf" if row.get("reply_kind") == "vcf" else "vct")
            return {"class": kind, "ply": row["ply"], "row": row}
        # Already lost or no safe alternative: the real mistake lies earlier.
        earlier = [r for r in reviewed if r["ply"] < row["ply"]]
        if earlier:
            return {"class": "lost_before_horizon", "ply": earlier[-1]["ply"], "row": earlier[-1],
                    "later_ply": row["ply"]}
        return {"class": "eval_drift", "ply": row["ply"], "row": row, "ep_loss": None}
    drift = [r for r in reviewed if r["ep_loss"] is not None]
    if drift:
        worst = max(drift, key=lambda r: r["ep_loss"])
        return {"class": "eval_drift", "ply": worst["ply"], "row": worst, "ep_loss": worst["ep_loss"]}
    return {"class": "eval_drift", "ply": reviewed[0]["ply"] if reviewed else None,
            "row": reviewed[0] if reviewed else None, "ep_loss": None}


# ---------------------------------------------------------------- verification

def _tuple_move(value: Any) -> Move:
    return int(value[0]), int(value[1])


def _deep_rows(analyzer: Analyzer, prefix: list[Move], played: Move, side: str, ms: int) -> list[dict]:
    rows = [analyzer(prefix + [played], ms=ms, from_ply=len(prefix), side=side) for _ in range(2)]
    if any(len(r) != 1 for r in rows):
        raise AnalyzerError("deep analysis returned an unexpected row count")
    return [r[0] for r in rows]


def _survives(analyzer: Analyzer, prefix: list[Move], alt: Move, side: str, ms: int) -> bool:
    for row in _deep_rows(analyzer, prefix, alt, side, ms):
        if row.get("played_allows_forced_loss") or row.get("forbidden"):
            return False
    return True


def verify_avoid(analyzer: Analyzer, prefix: list[Move], played: Move, side: str, ms: int,
                 require_proof: bool) -> Optional[dict]:
    """Deep check that `played` loses by proof (unless step-back) and some alternative survives."""
    deep = _deep_rows(analyzer, prefix, played, side, ms)
    for row in deep:
        if row.get("forced") in ("loss", "no_alternative"):
            return None
        if require_proof and not row.get("played_allows_forced_loss"):
            return None
    options: list[Move] = []
    for row in deep:
        for move in [row.get("best")] + [t.get("move") for t in row.get("top", [])]:
            if move and _tuple_move(move) != played and _tuple_move(move) not in options:
                options.append(_tuple_move(move))
    for alt in options[:MAX_SURVIVOR_TRIES]:
        if _survives(analyzer, prefix, alt, side, ms):
            return {"survivor": alt, "reply_kind": deep[0].get("reply_kind", "none")}
    return None


def verify_win(analyzer: Analyzer, prefix: list[Move], played: Move, side: str, ms: int) -> Optional[dict]:
    deep = _deep_rows(analyzer, prefix, played, side, ms)
    if not all(r.get("forced") == "win" and r.get("played_missed_forced_win") for r in deep):
        return None
    best = {_tuple_move(r["best"]) for r in deep}
    if len(best) != 1:
        return None
    good = [next(iter(best))]
    for entry in deep[0].get("top", []):
        move = _tuple_move(entry["move"])
        if move in good or move == played or entry.get("score", 0) < MATE_SCORE:
            continue
        rows = _deep_rows(analyzer, prefix, move, side, ms)
        if all(r.get("forced") == "win" and not r.get("played_missed_forced_win")
               and not r.get("played_allows_forced_loss") for r in rows):
            good.append(move)
    return {"good": good}


def still_lost(analyzer: Analyzer, moves: list[Move], later: int, side: str, ms: int) -> bool:
    """True when the later loser ply is lost at verify depth (forced loss or no safe alternative)."""
    deep = _deep_rows(analyzer, moves[:later], moves[later], side, ms)
    return all(r.get("forced") in ("loss", "no_alternative") for r in deep)


def verify_candidate(analyzer: Analyzer, cand: dict, moves: list[Move], loser: str, ms: int) -> Optional[dict]:
    ply = cand["ply"]
    prefix, played = moves[:ply], moves[ply]
    if cand["class"] == "missed_win":
        return verify_win(analyzer, prefix, played, loser, ms)
    if cand["class"] == "forbidden":
        return {}
    step_back = cand["class"] == "lost_before_horizon"
    # A step-back candidate has no proof of its own: it needs a surviving alternative AND the actual
    # replies must still lead to a lost position at verify depth.
    if step_back and not still_lost(analyzer, moves, cand["later_ply"], loser, ms):
        return None
    return verify_avoid(analyzer, prefix, played, loser, ms, require_proof=not step_back)


# --------------------------------------------------------------------- puzzles

def puzzle_type(cls: str) -> str:
    return {"missed_win": "win", "forbidden": "forbidden"}.get(cls, "avoid")


def dedupe_key(kind: str, prefix: list[Move], played: Move) -> tuple:
    pos = position_key(prefix)
    if kind == "avoid":
        return (kind, pos, canonical_move(prefix, played))
    return (kind, pos)


def load_existing_keys(directory: Path) -> set[tuple]:
    keys: set[tuple] = set()
    for path in sorted(directory.glob("*.txt")) if directory.is_dir() else []:
        fields: dict[str, str] = {}
        for line in path.read_text(encoding="utf-8").splitlines():
            line = line.split("#", 1)[0].strip()
            if ":" in line:
                key, _, value = line.partition(":")
                fields[key.strip()] = value.strip()
        try:
            moves = [tuple(int(x) for x in p.split(",")) for p in fields.get("moves", "").split()]
            kind = fields.get("type", "")
            if kind == "avoid":
                for bad in fields.get("bad", "").split():
                    keys.add(dedupe_key(kind, moves, tuple(int(x) for x in bad.split(","))))
            elif kind:
                keys.add(dedupe_key(kind, moves, (0, 0)))
        except ValueError:
            continue
    return keys


def puzzle_name(kind: str, prefix: list[Move], played: Move) -> str:
    """Stable puzzle name; avoid puzzles hash the canonical bad move too so one prefix can hold several."""
    digest = position_key(prefix)
    if kind == "avoid":
        digest = hashlib.sha1(repr((digest, canonical_move(prefix, played))).encode()).hexdigest()
    return f"m_{digest[:8]}_{kind}"[:PUZZLE_NAME_MAX]


def puzzle_text(name: str, kind: str, expect: str, prefix: list[Move], extra: dict, provenance: str) -> str:
    lines = [f"# {provenance}"]
    if kind == "win":
        lines.append("# good list may be incomplete: only winning first moves seen in the deep top moves")
    lines += [f"name: {name}", f"type: {kind}", f"expect: {expect}",
              "moves: " + " ".join(f"{r},{c}" for r, c in prefix)]
    if kind == "avoid":
        lines.append("bad: " + " ".join(f"{r},{c}" for r, c in extra["bad"]))
    elif kind == "win":
        lines.append("good: " + " ".join(f"{r},{c}" for r, c in extra["good"]))
    return "\n".join(lines) + "\n"


# ------------------------------------------------------------------------ driver

def interleave_by_source(todo: list[dict], limit: int) -> list[dict]:
    """Take up to `limit` games round-robin across sources so no shard or opening block dominates."""
    by_source: dict[str, list[dict]] = {}
    for item in todo:
        by_source.setdefault(item["source"], []).append(item)
    picked: list[dict] = []
    for round_items in zip_longest(*by_source.values()):
        picked.extend(item for item in round_items if item is not None)
    return picked[:limit]


def mine(games: list[tuple[str, dict]], analyzer: Analyzer, *, side: Optional[str] = None,
         analyze_ms: int = 500, verify_ms: int = 5000, existing_dir: Optional[Path] = None,
         max_games: int = 0, jobs: int = 3) -> dict:
    """Mine lost games. Returns {candidates, puzzles, bugs, opponent_faults, errors, duplicates, lost_games}."""
    bugs: list[dict] = []
    opponent_faults: list[dict] = []
    todo: list[dict] = []
    for source, game in games:
        reason = game.get("reason")
        loser_color = {"BLACK": "WHITE", "WHITE": "BLACK"}.get(game.get("winner_color"))
        names = {"BLACK": game.get("black"), "WHITE": game.get("white")}
        if reason in BUG_REASONS:
            fault = {"source": source, "game": game.get("game_index"), "reason": reason,
                     "detail": safe_text(game.get("detail", ""), 120)}
            # The loser committed the fault. Only ours is a bug signal; an unknown loser stays one.
            if side is None or loser_color is None or names[loser_color] == side:
                bugs.append(fault)
            else:
                opponent_faults.append(fault)
            continue
        if loser_color is None or reason not in OK_REASONS:
            continue
        if side is not None and names[loser_color] != side:
            continue
        clean = sanitize(game)
        if clean is None:
            bugs.append({"source": source, "game": game.get("game_index"), "reason": "MALFORMED_MOVES", "detail": ""})
            continue
        moves, opening = clean
        loser = "B" if loser_color == "BLACK" else "W"
        todo.append({"source": source, "game": game.get("game_index"), "moves": moves, "opening": opening,
                     "loser": loser, "loser_name": names[loser_color]})
    if max_games > 0:
        todo = interleave_by_source(todo, max_games)

    errors: list[dict] = []

    def phase_one(item: dict) -> dict:
        try:
            reviewed = analyze_game(analyzer, item["moves"], item["opening"], item["loser"], analyze_ms)
        except (AnalyzerError, ValueError, KeyError, TypeError) as exc:
            return {**item, "error": str(exc)}
        return {**item, "cand": find_candidate(reviewed, item["moves"], item["opening"], item["loser"])}

    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        analyzed = list(pool.map(phase_one, todo))

    seen = load_existing_keys(existing_dir) if existing_dir else set()
    records: list[dict] = []
    groups: dict[tuple, list[dict]] = {}
    duplicates = 0
    for item in analyzed:
        if "error" in item:
            errors.append({"source": item["source"], "game": item["game"], "error": item["error"]})
            continue
        cand = item["cand"]
        rec = {"source": item["source"], "game": item["game"], "loser": item["loser_name"],
               "class": cand["class"], "ply": cand["ply"], "verified": False, "emitted": False,
               "ep_loss": cand.get("ep_loss"), "plies": len(item["moves"])}
        if cand["ply"] is not None:
            rec["played"] = list(item["moves"][cand["ply"]])
        records.append(rec)
        if cand["class"] == "eval_drift" or cand["ply"] is None:
            continue
        kind = puzzle_type(cand["class"])
        key = dedupe_key(kind, item["moves"][:cand["ply"]], item["moves"][cand["ply"]])
        if key in seen:
            duplicates += 1
            rec["duplicate"] = True
            continue
        groups.setdefault(key, []).append({"item": item, "cand": cand, "rec": rec, "kind": kind})

    def phase_two(entries: list[dict]) -> tuple[Optional[dict], Optional[dict]]:
        """Verify games of one position in turn until one verifies; a failure never hides the others."""
        for entry in entries:
            item, cand = entry["item"], entry["cand"]
            try:
                verdict = verify_candidate(analyzer, cand, item["moves"], item["loser"], verify_ms)
            except (AnalyzerError, ValueError, KeyError, TypeError) as exc:
                errors.append({"source": item["source"], "game": item["game"], "error": str(exc)})
                continue
            if verdict is not None:
                return entry, verdict
        return None, None

    with ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        outcomes = list(pool.map(phase_two, groups.values()))

    puzzles: list[dict] = []
    for entries, (winner, verdict) in zip(groups.values(), outcomes):
        if winner is None:
            continue
        # The key counts as seen only once a game verified; the games after it at the key are duplicates.
        for entry in entries[entries.index(winner) + 1:]:
            duplicates += 1
            entry["rec"]["duplicate"] = True
        item, cand, rec, kind = winner["item"], winner["cand"], winner["rec"], winner["kind"]
        rec["verified"] = True
        rec["emitted"] = True
        ply = cand["ply"]
        prefix, played = item["moves"][:ply], item["moves"][ply]
        if cand["class"] in ("allowed_vcf", "allowed_vct") and verdict.get("reply_kind") in ("vcf", "vct") \
                and cand["row"].get("reply_kind") not in ("vcf", "vct"):
            rec["class"] = "allowed_" + verdict["reply_kind"]
        extra = {"bad": [played]} if kind == "avoid" else dict(verdict)
        if kind == "avoid":
            rec["survivor"] = list(verdict["survivor"])
        provenance = (f"mined from {safe_text(item['source'], 60)} game {item['game']} ply {ply} "
                      f"({rec['class']}, {safe_text(item['loser_name'])} lost)")
        puzzles.append({"name": puzzle_name(kind, prefix, played), "kind": kind, "prefix": prefix,
                        "extra": extra, "provenance": provenance, "record": rec})
    return {"candidates": records, "puzzles": puzzles, "bugs": bugs, "opponent_faults": opponent_faults,
            "errors": errors, "duplicates": duplicates, "lost_games": len(todo)}


def phase_label(ply: int) -> str:
    return next(label for lo, hi, label in PHASES if lo <= ply < hi)


def write_outputs(result: dict, out: Path, runner: Optional[PuzzleRunner]) -> str:
    puzzle_dir = out / "puzzles"
    puzzle_dir.mkdir(parents=True, exist_ok=True)
    for stale in puzzle_dir.glob("*.txt"):
        stale.unlink()

    def write_all(expect: dict[str, str]) -> None:
        for p in result["puzzles"]:
            text = puzzle_text(p["name"], p["kind"], expect.get(p["name"], "known-fail"), p["prefix"],
                               p["extra"], p["provenance"])
            (puzzle_dir / f"{p['name']}.txt").write_text(text, encoding="utf-8", newline="\n")

    write_all({p["name"]: "pass" for p in result["puzzles"]} if runner else {})
    measured = False
    runner_error = ""
    if runner and result["puzzles"]:
        try:
            passes = runner(puzzle_dir)
        except (OSError, subprocess.SubprocessError) as exc:
            # Keep the mined puzzles and the report; they are simply not measured.
            runner_error = type(exc).__name__
            write_all({})
        else:
            expect = {p["name"]: ("pass" if passes.get(p["name"], False) else "known-fail")
                      for p in result["puzzles"]}
            write_all(expect)
            measured = True
            for p in result["puzzles"]:
                p["record"]["expect"] = expect[p["name"]]
    with (out / "candidates.jsonl").open("w", encoding="utf-8", newline="\n") as stream:
        for rec in result["candidates"]:
            stream.write(json.dumps(rec) + "\n")

    counts = Counter(c["class"] for c in result["candidates"])
    verified = Counter(c["class"] for c in result["candidates"] if c["verified"])
    lines = ["# Loss mining summary", ""]
    if result["bugs"] or result["errors"]:
        lines += ["## BUG SIGNALS (excluded from mining)", ""]
        for bug in result["bugs"]:
            lines.append(f"- **{bug['reason']}** in {bug['source']} game {bug['game']}: {bug['detail']}")
        for err in result["errors"]:
            lines.append(f"- **ANALYZER ERROR** in {err['source']} game {err['game']}: {safe_text(err['error'], 160)}")
        lines.append("")
    lines += [f"Lost games analyzed: {result['lost_games']}", f"Duplicate positions skipped: {result['duplicates']}",
              f"Puzzles emitted: {len(result['puzzles'])}"
              + ("" if measured or not result["puzzles"] else
                 f" (expect not measured: puzzle runner failed ({runner_error}))" if runner_error else
                 " (expect not measured: no puzzle runner)")]
    wins = sum(1 for p in result["puzzles"] if p["kind"] == "win")
    if wins:
        lines.append(f"Win puzzles: {wins} (the good list may be incomplete: review before adding)")
    if result.get("opponent_faults"):
        lines += ["", "## Opponent faults (informational, not our bugs)", ""]
        for fault in result["opponent_faults"]:
            lines.append(f"- {fault['reason']} in {fault['source']} game {fault['game']}: {fault['detail']}")
    lines += ["", "## Weakness classes", "", "| class | games | verified |", "|---|---|---|"]
    for cls in CLASSES:
        lines.append(f"| {cls} | {counts.get(cls, 0)} | {verified.get(cls, 0)} |")
    lines += ["", "## Decisive ply by game phase", "", "| phase | games |", "|---|---|"]
    phases = Counter(phase_label(c["ply"]) for c in result["candidates"] if c["ply"] is not None)
    for _, _, label in PHASES:
        lines.append(f"| {label} | {phases.get(label, 0)} |")
    lines += ["", "## Examples", ""]
    for rec in result["candidates"][:20]:
        where = f"{rec['source']} game {rec['game']} ply {rec['ply']}"
        status = "puzzle" if rec["emitted"] else ("duplicate" if rec.get("duplicate") else "not emitted")
        lines.append(f"- {rec['class']}: {where} ({status})")
    text = "\n".join(lines) + "\n"
    (out / "summary.md").write_text(text, encoding="utf-8", newline="\n")
    return text


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("inputs", nargs="+", type=Path, help="arena JSONL files or directories")
    parser.add_argument("--side", default=None, help="our bot's name in the logs (default: every side that lost)")
    parser.add_argument("--bot", default="build/release/omok_bot.exe", help="engine used for analysis")
    parser.add_argument("--analyze-ms", type=int, default=500)
    parser.add_argument("--verify-ms", type=int, default=5000)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--max-games", type=int, default=0, help="analyze at most this many lost games (0 = all)")
    parser.add_argument("--jobs", type=int, default=3, help="parallel engine analyses (each uses 1 thread)")
    parser.add_argument("--existing-puzzles", type=Path, default=_REPO_ROOT / "tests" / "puzzles")
    parser.add_argument("--puzzle-runner", default=None, help="test_puzzles executable (default: next to --bot)")
    args = parser.parse_args(argv)
    if not (1 <= args.analyze_ms <= 30000 and 1 <= args.verify_ms <= 30000):
        parser.error("--analyze-ms and --verify-ms must be in 1..30000")
    runner_path = Path(args.puzzle_runner) if args.puzzle_runner else Path(args.bot).with_name(
        "test_puzzles" + Path(args.bot).suffix)
    runner = make_puzzle_runner(str(runner_path)) if runner_path.exists() else None
    games = load_games(iter_game_files(args.inputs))
    result = mine(games, make_engine_analyzer(args.bot), side=args.side, analyze_ms=args.analyze_ms,
                  verify_ms=args.verify_ms, existing_dir=args.existing_puzzles, max_games=args.max_games,
                  jobs=args.jobs)
    print(write_outputs(result, args.out, runner))
    if result["bugs"] or result["errors"]:
        print(f"BUG SIGNALS: {len(result['bugs'])} game(s) ended abnormally, {len(result['errors'])} analyzer error(s)",
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
