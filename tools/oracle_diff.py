"""Diagnose where our root search disagrees with a stronger local engine (Rapfi).

For positions mined from lost games (lost_before_horizon / allowed_vct puzzles) this asks Rapfi
for its move over pbrain, then asks our own --analyze mode to describe that same move (probe):
was it generated, cut by the root cap, searched shallow, or fully searched but ranked low.
Rapfi is only a diagnostic oracle. The output states hypotheses about features, never weights,
and nothing here feeds engine parameters.

    python tools/oracle_diff.py --bot build/release/omok_bot.exe \
        --rapfi tools/engines/rapfi/pbrain-rapfi-windows-avx2.exe \
        --mining-dir <loss-mining-dir> [--mining-dir ...] --out <output-dir>
"""

from __future__ import annotations

import argparse
import hashlib
import json
import queue
import re
import subprocess
import sys
import threading
import time
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Any, Optional

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tools.mine_losses import position_key  # noqa: E402

BOARD = 15
RULE_RENJU = 4
PILOT_CLASSES = ("lost_before_horizon", "allowed_vct")
MATE_THRESHOLD = 999000
Move = tuple[int, int]

_MOVE_RE = re.compile(r"^\s*(\d+)\s*,\s*(\d+)\s*$")
_DEPTH_RE = re.compile(r"Depth\s+(\d+)-(\d+)\s*\|\s*Eval\s+(-?\d+)\s*\|\s*Time\s+(\d+)ms\s*\|\s*(.*)$")
_STATIC_RE = re.compile(r"Static Eval\[(\w+)\]:\s*(-?\d+)")
_TT_RE = re.compile(r"^\s*(depth|value|eval|bestmove):\s*(?:\(([<>=])\)\s*)?(\S+)")
_CELL_RE = re.compile(r"^([A-Za-z])(\d{1,2})$")
_HEADER_RE = re.compile(r"^#\s*mined from (\S+) game (\d+) ply (\d+) \((\w+),")
_RC_RE = re.compile(r"(\d+),(\d+)")
_TIMEOUT = object()  # Queue sentinel: nothing arrived in time (a blank engine line is not a timeout).


# ------------------------------------------------------------------ pbrain parsing

def parse_cell(token: str) -> Optional[Move]:
    """Rapfi prints cells as a column letter plus a 1-based row number (H7 -> r=6, c=7)."""
    m = _CELL_RE.match(token)
    if not m:
        return None
    c, r = ord(m.group(1).upper()) - ord("A"), int(m.group(2)) - 1
    return (r, c) if 0 <= r < BOARD and 0 <= c < BOARD else None


def parse_move_line(line: str) -> Optional[Move]:
    """A pbrain move reply `x,y` (x = column, y = row) as (r, c)."""
    m = _MOVE_RE.match(line)
    if not m:
        return None
    x, y = int(m.group(1)), int(m.group(2))
    return (y, x) if 0 <= x < BOARD and 0 <= y < BOARD else None


def parse_message(text: str) -> Optional[dict]:
    """Parse a `MESSAGE Depth d-sel | Eval e | Time t | pv...` search line, else None."""
    m = _DEPTH_RE.search(text)
    if not m:
        return None
    pv = [cell for cell in (parse_cell(tok) for tok in m.group(5).split()) if cell is not None]
    return {"depth": int(m.group(1)), "sel_depth": int(m.group(2)), "eval": int(m.group(3)),
            "time_ms": int(m.group(4)), "pv": pv}


def parse_trace(lines: list[str]) -> dict:
    """Parse TRACESEARCH output (static eval, side, and the transposition entry at the root)."""
    out: dict[str, Any] = {}
    for raw in lines:
        text = raw[len("MESSAGE"):].strip() if raw.upper().startswith("MESSAGE") else raw.strip()
        m = _STATIC_RE.search(text)
        if m:
            out["static_side"] = m.group(1)
            out["static_eval"] = int(m.group(2))
            continue
        m = _TT_RE.match(text)
        if not m:
            continue
        key, bound, value = m.group(1), m.group(2), m.group(3)
        if key == "bestmove":
            out["tt_bestmove"] = parse_cell(value)
        elif value.lstrip("+-").isdigit():
            out[{"value": "tt_value", "eval": "tt_eval", "depth": "tt_depth"}[key]] = int(value)
            if key == "value":
                out["tt_bound"] = bound or "="
    return out


class PbrainReader:
    """Minimal pbrain client that keeps every line the engine prints (unlike arena's adapter)."""

    def __init__(self, command: list[str], cwd: Optional[Path] = None, threads: int = 1) -> None:
        self.proc = subprocess.Popen(command, cwd=cwd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT, text=True, bufsize=1, encoding="utf-8")
        self._lines: "queue.Queue[Optional[str]]" = queue.Queue()
        threading.Thread(target=self._pump, daemon=True).start()
        self._send("START 15")
        for line in (f"INFO rule {RULE_RENJU}", "INFO timeout_match 100000000", "INFO time_left 100000000",
                     f"INFO thread_num {threads}", "INFO max_memory 0", "INFO game_type 1"):
            self._send(line)

    def _pump(self) -> None:
        assert self.proc.stdout is not None
        for line in self.proc.stdout:
            self._lines.put(line.rstrip("\r\n"))
        self._lines.put(None)

    def _send(self, line: str) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()

    def _set_turn_ms(self, ms: int) -> None:
        self._send(f"INFO timeout_turn {ms}")

    def _read(self, timeout_s: float) -> Any:
        try:
            return self._lines.get(timeout=max(0.0, timeout_s))
        except queue.Empty:
            return _TIMEOUT

    def _send_board(self, moves: list[Move]) -> None:
        """`BOARD` lists stones as x,y,field where field 1 is the side to move's own stone."""
        self._send("BOARD")
        mover = len(moves) % 2
        for i, (r, c) in enumerate(moves):
            self._send(f"{c},{r},{1 if i % 2 == mover else 2}")
        self._send("DONE")

    def _quiet(self, quiet_ms: int, max_ms: int) -> list[str]:
        out: list[str] = []
        end = time.monotonic() + max_ms / 1000.0
        while time.monotonic() < end:
            item = self._read(min(quiet_ms / 1000.0, end - time.monotonic()))
            if item is None or item is _TIMEOUT:
                break
            out.append(item)
        return out

    def think(self, moves: list[Move], think_ms: int, grace_ms: int = 3000) -> dict:
        """Search `moves` (side to move = len(moves) % 2) and return the move plus every MESSAGE."""
        self._set_turn_ms(think_ms)
        self._send_board(moves)
        start = time.monotonic()
        deadline = start + (think_ms + grace_ms) / 1000.0
        messages: list[str] = []
        while True:
            item = self._read(deadline - time.monotonic())
            if item is None:
                raise RuntimeError("pbrain engine exited before answering")
            if item is _TIMEOUT:
                raise TimeoutError(f"no move within {think_ms + grace_ms} ms")
            move = parse_move_line(item)
            if move is not None:
                elapsed = int((time.monotonic() - start) * 1000)
                parsed = [p for p in (parse_message(x) for x in messages) if p]
                return {"move": move, "elapsed_ms": elapsed, "messages": messages,
                        "last": parsed[-1] if parsed else None}
            messages.append(item)

    def trace(self) -> dict:
        """Static evaluation and root TT entry of the current position (TRACESEARCH, if supported)."""
        self._send("TRACESEARCH")
        lines = self._quiet(250, 3000)
        return parse_trace(lines)

    def evaluate(self, moves: list[Move], probe_ms: int) -> dict:
        """Short search then TRACESEARCH for a position; the move reply is discarded."""
        result = self.think(moves, probe_ms)
        trace = self.trace()
        trace["search_eval"] = result["last"]["eval"] if result["last"] else None
        # Value for the side to move: the searched value when printed, else TT value, else static.
        for key in ("search_eval", "tt_value", "static_eval"):
            if trace.get(key) is not None:
                trace["value"] = trace[key]
                break
        return trace

    def close(self) -> None:
        try:
            self._send("END")
        except OSError:
            pass
        try:
            self.proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        for stream in (self.proc.stdin, self.proc.stdout):
            try:
                if stream:
                    stream.close()
            except OSError:
                pass  # The engine already exited; a failed flush on its stdin is expected.


# ------------------------------------------------------------------------- pilot

def parse_puzzle(path: Path) -> Optional[dict]:
    """Return {source, game, ply, cls, prefix, played} for a mined avoid puzzle, else None."""
    cls = source = game = ply = None
    prefix: list[Move] = []
    bad: list[Move] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        header = _HEADER_RE.match(line)
        if header:
            source, game, ply, cls = header.group(1), int(header.group(2)), int(header.group(3)), header.group(4)
        elif line.startswith("moves:"):
            prefix = [(int(a), int(b)) for a, b in _RC_RE.findall(line)]
        elif line.startswith("bad:"):
            bad = [(int(a), int(b)) for a, b in _RC_RE.findall(line)]
    if cls is None or not bad:
        return None
    return {"puzzle": path.name, "source": source, "game": game, "ply": ply, "cls": cls,
            "prefix": prefix, "played": bad[0]}


def select_pilot(mining_dirs: list[Path], per_class: int, seed: int = 0) -> list[dict]:
    """Deduplicated, source-interleaved pilot of `per_class` positions for each pilot class."""
    pools: dict[str, list[dict]] = {c: [] for c in PILOT_CLASSES}
    seen: set[str] = set()
    for directory in mining_dirs:
        for path in sorted((directory / "puzzles").glob("*.txt")):
            item = parse_puzzle(path)
            if item is None or item["cls"] not in pools:
                continue
            key = position_key(item["prefix"])
            if key in seen:
                continue
            seen.add(key)
            item["key"] = key
            item["dir"] = directory.name
            pools[item["cls"]].append(item)
    pilot: list[dict] = []
    for cls in PILOT_CLASSES:
        ordered = sorted(pools[cls], key=lambda it: hashlib.sha1(f"{seed}:{it['key']}".encode()).hexdigest())
        by_dir: dict[str, list[dict]] = {}
        for it in ordered:
            by_dir.setdefault(it["dir"], []).append(it)
        picked: list[dict] = []
        while len(picked) < per_class and any(by_dir.values()):
            for name in sorted(by_dir):
                if by_dir[name] and len(picked) < per_class:
                    picked.append(by_dir[name].pop(0))
        pilot.extend(picked)
    return pilot


# -------------------------------------------------------------------- our engine

def run_analyzer(bot: str, moves: list[Move], from_ply: int, probe: list[Move], ms: int,
                 timeout_s: float = 120.0) -> dict:
    """Run `omok_bot --analyze` for one ply; returns the row of that ply."""
    request = {"moves": [list(m) for m in moves], "probe": [list(m) for m in probe]}
    proc = subprocess.run([bot, "--analyze", "--analyze-ms", str(ms), "--threads", "1", "--multipv", "8",
                           "--analyze-from", str(from_ply)], input=json.dumps(request) + "\n",
                          capture_output=True, text=True, timeout=timeout_s, encoding="utf-8")
    rows = [json.loads(line) for line in proc.stdout.splitlines() if line.startswith('{"ply"')]
    if proc.returncode != 0 or not rows:
        raise RuntimeError(f"analyzer failed (exit {proc.returncode}): {proc.stderr.strip()[:200]}")
    return rows[0]


# ---------------------------------------------------------------- classification

def classify(row: dict, rapfi_move: Move) -> tuple[str, str, Optional[dict]]:
    """Return (class, detail, report-of-rapfi-move) comparing Rapfi's move with our raw choice."""
    raw_best = tuple(row["raw_best"])
    if tuple(rapfi_move) == raw_best:
        return "d", "same_move", _report(row, rapfi_move)
    report = _report(row, rapfi_move)
    if report is None:
        return "e", "no_report", None
    status = report["status"]
    if status in ("not_generated", "cut_cap", "filtered", "unsearched", "occupied"):
        return "a", status, report
    if status == "shallow":
        return "b", "shallow", report
    if status == "full":
        return "c", f"rank_{report['rank']}", report
    return "e", status, report  # "shortcut": the search ended before ranking any root move.


def _report(row: dict, move: Move) -> Optional[dict]:
    for report in row.get("moves", []):
        if tuple(report["move"]) == tuple(move):
            return report
    return None


FEATURE_KEYS = ("flex4", "block4", "flex3", "block3", "flex2")


def flatten_features(report: Optional[dict]) -> dict[str, float]:
    features = report.get("features") if report else None
    if not features:
        return {}
    flat: dict[str, float] = {}
    for group in ("own", "removed"):
        for key in FEATURE_KEYS:
            flat[f"{group}_{key}"] = features[group][key]
    for key in ("four_three", "three_three", "four_four"):
        flat[key] = 1.0 if features[key] else 0.0
    flat["dist_last1"] = features["dist_last1"]
    flat["dist_last2"] = features["dist_last2"]
    return flat


def aggregate_differences(cases: list[dict]) -> list[dict]:
    """Mean feature values of Rapfi's move vs our raw choice over class (c) cases."""
    rows: list[dict] = []
    pairs = [(flatten_features(c["rapfi_report"]), flatten_features(c["raw_report"])) for c in cases]
    pairs = [(a, b) for a, b in pairs if a and b]
    if not pairs:
        return rows
    for key in pairs[0][0]:
        rapfi = [a[key] for a, _ in pairs]
        ours = [b[key] for _, b in pairs]
        rows.append({"feature": key, "n": len(pairs), "rapfi_mean": sum(rapfi) / len(rapfi),
                     "ours_mean": sum(ours) / len(ours),
                     "diff": (sum(rapfi) - sum(ours)) / len(pairs),
                     "rapfi_higher": sum(1 for x, y in zip(rapfi, ours) if x > y),
                     "ours_higher": sum(1 for x, y in zip(rapfi, ours) if x < y)})
    return sorted(rows, key=lambda r: -abs(r["diff"]))


# ------------------------------------------------------------------------ driver

def diagnose(item: dict, bot: str, reader: PbrainReader, rapfi_ms: int, bot_ms: int,
             eval_ms: int = 200) -> dict:
    prefix, played = item["prefix"], item["played"]
    result: dict[str, Any] = {k: item[k] for k in ("puzzle", "source", "game", "ply", "cls")}
    result["side"] = "B" if len(prefix) % 2 == 0 else "W"
    result["prefix_len"] = len(prefix)
    result["played"] = list(played)
    oracle = reader.think(prefix, rapfi_ms)
    rapfi_move = oracle["move"]
    result["rapfi_move"] = list(rapfi_move)
    result["rapfi_ms"] = oracle["elapsed_ms"]
    result["rapfi_last"] = oracle["last"]
    result["rapfi_messages"] = [m for m in oracle["messages"] if m.upper().startswith("MESSAGE")][-6:]
    result["rapfi_root"] = reader.trace()
    row = run_analyzer(bot, prefix + [played], len(prefix), [rapfi_move], bot_ms)
    cls, detail, report = classify(row, rapfi_move)
    raw_best = tuple(row["raw_best"])
    raw_report = _report(row, raw_best)
    result.update({"class": cls, "detail": detail, "raw_best": row["raw_best"],
                   "rapfi_is_played": tuple(rapfi_move) == tuple(played),
                   "raw_best_score": row["raw_best_score"], "search_depth": row["search_depth"],
                   "multipv": row["multipv"], "search": row["search"],
                   "unseen": row["raw_best_score"] > -MATE_THRESHOLD,
                   "rapfi_report": report, "raw_report": raw_report,
                   "played_report": _report(row, played)})
    if report is not None and report.get("rank", -1) > 0:
        result["score_gap"] = row["raw_best_score"] - report["score"]
    # Rapfi's own short-search value (mover's view) of each move, to compare with our ordering.
    values: dict[str, Optional[int]] = {}
    for name, move in (("played", played), ("raw", raw_best), ("rapfi", rapfi_move)):
        try:
            after = reader.evaluate(prefix + [move], eval_ms)
            values[name] = -after["value"] if after.get("value") is not None else None
        except (RuntimeError, TimeoutError):
            values[name] = None
    result["rapfi_values"] = values
    return result


def format_cell(move: Optional[Move]) -> str:
    return "-" if move is None else f"({move[0]},{move[1]})"


def _feature_text(report: Optional[dict]) -> str:
    flat = flatten_features(report)
    if not flat:
        return "no features"
    parts = [f"{k}={int(v) if float(v).is_integer() else v}" for k, v in flat.items()
             if v and not k.startswith("dist")]
    return ", ".join(parts) or "builds and removes nothing"


def annotate(r: dict) -> str:
    rapfi, raw = tuple(r["rapfi_move"]), tuple(r["raw_best"])
    rep, rawrep = r["rapfi_report"], r["raw_report"] or {}
    values = r.get("rapfi_values", {})
    return (f"- `{r['puzzle']}` ({r['cls']}, ply {r['prefix_len']}, {r['side']} to move): we played "
            f"{format_cell(tuple(r['played']))}, our raw choice {format_cell(raw)} (score {r['raw_best_score']}, "
            f"depth {r['search_depth']}); Rapfi plays {format_cell(rapfi)}, which we searched to the final depth "
            f"and ranked {rep['rank']} (score {rep['score']}, gen index {rep['gen_index']}, "
            f"re-searches {rep['re_searches']}). Rapfi values for the mover: raw choice {values.get('raw')}, "
            f"its own move {values.get('rapfi')}, played {values.get('played')}. "
            f"Features of Rapfi's move: {_feature_text(rep)} (dist to last two: {rep['features']['dist_last1']}, "
            f"{rep['features']['dist_last2']}); ours: {_feature_text(rawrep)} "
            f"(dist {rawrep.get('features', {}).get('dist_last1')}, {rawrep.get('features', {}).get('dist_last2')}).")


def render_markdown(results: list[dict], failures: list[dict], settings: dict) -> str:
    counts = Counter(r["class"] for r in results)
    unseen = [r for r in results if r["unseen"]]
    seen_loss = [r for r in results if not r["unseen"]]
    lines = ["# Oracle diff diagnosis (hypotheses only, no weights)", "",
             f"Pilot positions: {len(results)} analysed, {len(failures)} failed. "
             f"Rapfi {settings['rapfi_ms']} ms, 1 thread; ours {settings['bot_ms']} ms, 1 thread.",
             f"Our raw search already shows a forced loss in {len(seen_loss)} of them (nothing to find: "
             f"mostly class d); {len(unseen)} do not, and those are the diagnostic ones.", "",
             "| class | meaning | all | our search sees no loss | our search sees the loss |",
             "|---|---|---|---|---|"]
    names = {"a": "Rapfi move not generated / cut / filtered", "b": "generated but searched shallow",
             "c": "searched at the final depth but ranked below our choice", "d": "same move as our raw choice",
             "e": "no root ranking (search shortcut)"}
    for key in "abcde":
        lines.append(f"| ({key}) | {names[key]} | {counts.get(key, 0)} | "
                     f"{sum(1 for r in unseen if r['class'] == key)} | "
                     f"{sum(1 for r in seen_loss if r['class'] == key)} |")
    lines[4:4] = [f"Rapfi would have played the move we actually played in {sum(1 for r in results if r['rapfi_is_played'])} "
                  f"of {len(results)} ({sum(1 for r in seen_loss if r['rapfi_is_played'])} of those where our search sees the loss)."]
    by_cls = Counter((r["cls"], r["class"]) for r in unseen)
    lines += ["", "Split by mined class (our search sees no loss):", "",
              "| mined class | a | b | c | d | e |", "|---|---|---|---|---|---|"]
    for mined in PILOT_CLASSES:
        lines.append(f"| {mined} | " + " | ".join(str(by_cls.get((mined, k), 0)) for k in "abcde") + " |")
    detail = Counter(r["detail"] for r in results if r["class"] == "a")
    if detail:
        lines += ["", "(a) breakdown: " + ", ".join(f"{k}={v}" for k, v in sorted(detail.items()))]
    c_cases = [r for r in unseen if r["class"] == "c"]
    agg = aggregate_differences(c_cases)
    if agg:
        lines += ["", f"## Feature differences, class (c), our search sees no loss, n={len(c_cases)}", "",
                  "Mean over cases of Rapfi's move vs our raw choice (own = threats the mover builds, "
                  "removed = opponent threats the cell denies).", "",
                  "| feature | rapfi mean | ours mean | diff | rapfi higher | ours higher |", "|---|---|---|---|---|---|"]
        for row in agg:
            lines.append(f"| {row['feature']} | {row['rapfi_mean']:.2f} | {row['ours_mean']:.2f} | "
                         f"{row['diff']:+.2f} | {row['rapfi_higher']} | {row['ours_higher']} |")
        lines += ["", "Hypotheses (unproven; small sample): features with the largest absolute difference "
                  "are candidates for a cheaper ordering/extension signal, to be tested by SPRT, "
                  "never fitted from this data."]
        examples = sorted((r for r in c_cases if "score_gap" in r), key=lambda r: -r["score_gap"])[:8]
        if examples:
            lines += ["", "## Annotated examples (largest gap between our raw score and our score of Rapfi's move)", ""]
            lines += [annotate(r) for r in examples]
    lines += ["", "## Per-position table", "",
              "| puzzle | mined | ply | played | rapfi | ours raw | class | detail | rank | rapfi eval | "
              "our raw score | depth |", "|---|---|---|---|---|---|---|---|---|---|---|---|"]
    for r in sorted(results, key=lambda x: (x["class"], x["puzzle"])):
        rapfi_eval = (r.get("rapfi_last") or {}).get("eval")
        rank = (r.get("rapfi_report") or {}).get("rank")
        lines.append(f"| {r['puzzle']} | {r['cls']} | {r['prefix_len']} | {format_cell(tuple(r['played']))} | "
                     f"{format_cell(tuple(r['rapfi_move']))} | {format_cell(tuple(r['raw_best']))} | "
                     f"{r['class']} | {r['detail']} | {rank if rank is not None else '-'} | "
                     f"{rapfi_eval if rapfi_eval is not None else '-'} | {r['raw_best_score']} | {r['search_depth']} |")
    if failures:
        lines += ["", "## Failures", ""] + [f"- {f['puzzle']}: {f['error']}" for f in failures]
    return "\n".join(lines) + "\n"


def write_outputs(results: list[dict], failures: list[dict], out: Path, settings: dict) -> None:
    out.mkdir(parents=True, exist_ok=True)
    with (out / "diag.jsonl").open("w", encoding="utf-8", newline="\n") as stream:
        for record in results:
            stream.write(json.dumps(record, sort_keys=True) + "\n")
        for record in failures:
            stream.write(json.dumps({"failure": True, **record}, sort_keys=True) + "\n")
    (out / "diag.md").write_text(render_markdown(results, failures, settings), encoding="utf-8", newline="\n")


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bot", required=True, help="our omok_bot executable")
    parser.add_argument("--rapfi", required=True, help="pbrain Rapfi executable")
    parser.add_argument("--mining-dir", action="append", required=True, type=Path,
                        help="loss-mining output directory holding puzzles/ (repeatable)")
    parser.add_argument("--out", required=True, type=Path, help="output directory (keep it outside the repo)")
    parser.add_argument("--per-class", type=int, default=20)
    parser.add_argument("--rapfi-ms", type=int, default=2000)
    parser.add_argument("--bot-ms", type=int, default=1650)
    parser.add_argument("--jobs", type=int, default=3)
    parser.add_argument("--seed", type=int, default=0)
    args = parser.parse_args(argv)

    pilot = select_pilot(args.mining_dir, args.per_class, args.seed)
    rapfi_path = Path(args.rapfi).resolve()
    settings = {"rapfi_ms": args.rapfi_ms, "bot_ms": args.bot_ms}
    results: list[dict] = []
    failures: list[dict] = []

    def worker(chunk: list[dict]) -> tuple[list[dict], list[dict]]:
        done: list[dict] = []
        failed: list[dict] = []
        reader = PbrainReader([str(rapfi_path)], cwd=rapfi_path.parent)
        try:
            for item in chunk:
                try:
                    done.append(diagnose(item, args.bot, reader, args.rapfi_ms, args.bot_ms))
                except (RuntimeError, TimeoutError, OSError, subprocess.SubprocessError, ValueError, KeyError) as exc:
                    failed.append({"puzzle": item["puzzle"], "error": f"{type(exc).__name__}: {exc}"})
        finally:
            reader.close()
        return done, failed

    jobs = max(1, args.jobs)
    chunks = [pilot[i::jobs] for i in range(jobs)]
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        for done, failed in pool.map(worker, [c for c in chunks if c]):
            results.extend(done)
            failures.extend(failed)
    write_outputs(results, failures, args.out, settings)
    print(f"wrote {args.out / 'diag.md'} ({len(results)} analysed, {len(failures)} failed)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
