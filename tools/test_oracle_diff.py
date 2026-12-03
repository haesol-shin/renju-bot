"""Tests for tools/oracle_diff.py using a fake pbrain engine (no Rapfi needed)."""

import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parents[1]
if str(_REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(_REPO_ROOT))

from tools import oracle_diff  # noqa: E402

FAKE_PBRAIN = textwrap.dedent('''
    import sys
    stones = []
    reading = False
    for raw in sys.stdin:
        line = raw.strip()
        if line == "BOARD":
            stones, reading = [], True
        elif reading and line != "DONE":
            stones.append(tuple(int(v) for v in line.split(",")))
        elif line == "DONE":
            reading = False
            own = sum(1 for s in stones if s[2] == 1)
            print(f"MESSAGE own={own} opp={len(stones) - own}", flush=True)
            print("MESSAGE Depth 7-9 | Eval -12 | Time 5ms | H7 G8 F9", flush=True)
            print("", flush=True)
            print("MESSAGE Depth 8-9 | Eval 34 | Time 9ms | J6 I10", flush=True)
            print("9,5", flush=True)
        elif line == "TRACESEARCH":
            print("MESSAGE Root Moves[3]: A1 B2 C3", flush=True)
            print("MESSAGE Static Eval[Black]: 230 (WDL 75.95, SF 200.00)", flush=True)
            print("MESSAGE TTEntry: (pv)", flush=True)
            print("MESSAGE   depth: 15", flush=True)
            print("MESSAGE   value: (>) 129", flush=True)
            print("MESSAGE   bestmove: F7", flush=True)
        elif line == "END":
            break
''')


def report(move, status, rank=-1, **features):
    base = {"own": {k: 0 for k in oracle_diff.FEATURE_KEYS},
            "removed": {k: 0 for k in oracle_diff.FEATURE_KEYS},
            "four_three": False, "three_three": False, "four_four": False,
            "dist_last1": 1, "dist_last2": 2}
    for key, value in features.items():
        group, _, name = key.partition("__")
        if name:
            base[group][name] = value
        else:
            base[key] = value
    return {"move": list(move), "status": status, "rank": rank, "score": 0, "gen_index": 3,
            "re_searches": 0, "features": base}


class ParsingTests(unittest.TestCase):
    def test_cells_and_moves(self):
        self.assertEqual(oracle_diff.parse_cell("H7"), (6, 7))
        self.assertEqual(oracle_diff.parse_cell("a15"), (14, 0))
        self.assertIsNone(oracle_diff.parse_cell("P1"))
        self.assertIsNone(oracle_diff.parse_cell("H16"))
        self.assertEqual(oracle_diff.parse_move_line("9,5"), (5, 9))
        self.assertIsNone(oracle_diff.parse_move_line("MESSAGE 9,5"))
        self.assertIsNone(oracle_diff.parse_move_line("15,3"))

    def test_search_message(self):
        msg = oracle_diff.parse_message("MESSAGE Depth 14-11 | Eval -230 | Time 457ms | I7 G9 G8")
        self.assertEqual((msg["depth"], msg["sel_depth"], msg["eval"], msg["time_ms"]), (14, 11, -230, 457))
        self.assertEqual(msg["pv"], [(6, 8), (8, 6), (7, 6)])
        self.assertIsNone(oracle_diff.parse_message("MESSAGE Speed 207K | Depth 17-32 | Eval -129"))

    def test_trace_output(self):
        trace = oracle_diff.parse_trace([
            "MESSAGE Static Eval[White]: -309 (WDL 82.42, SF 200.00)", "MESSAGE TTEntry: (pv)",
            "MESSAGE   depth: 10", "MESSAGE   value: (=) -230", "MESSAGE   eval: -309",
            "MESSAGE   bestmove: G9", "ERROR something unrelated"])
        self.assertEqual((trace["static_side"], trace["static_eval"]), ("White", -309))
        self.assertEqual((trace["tt_depth"], trace["tt_value"], trace["tt_bound"]), (10, -230, "="))
        self.assertEqual(trace["tt_bestmove"], (8, 6))
        self.assertEqual(oracle_diff.parse_trace(["ERROR Unknown command"]), {})


class FakePbrainTests(unittest.TestCase):
    def test_think_and_trace(self):
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "fake_pbrain.py"
            script.write_text(FAKE_PBRAIN, encoding="utf-8")
            reader = oracle_diff.PbrainReader([sys.executable, str(script)])
            try:
                result = reader.think([(7, 7), (6, 6), (8, 8)], 50)
                self.assertEqual(result["move"], (5, 9))
                # Three stones: the side to move (white) owns the 2nd, black's two are the opponent's.
                self.assertIn("MESSAGE own=1 opp=2", result["messages"])
                self.assertEqual(result["last"]["eval"], 34)
                self.assertEqual(result["last"]["pv"], [(5, 9), (9, 8)])
                trace = reader.trace()
                self.assertEqual((trace["static_eval"], trace["tt_depth"]), (230, 15))
                self.assertEqual(reader.evaluate([(7, 7)], 50)["search_eval"], 34)
            finally:
                reader.close()

    def test_engine_exit_is_reported(self):
        reader = oracle_diff.PbrainReader([sys.executable, "-c", "pass"])
        try:
            with self.assertRaises(RuntimeError):
                reader.think([(7, 7)], 50)
        finally:
            reader.close()


class ClassificationTests(unittest.TestCase):
    def row(self, rapfi_report):
        return {"raw_best": [7, 7], "moves": [report((7, 7), "full", 1), rapfi_report]}

    def test_each_class(self):
        self.assertEqual(oracle_diff.classify(self.row(report((1, 1), "full", 1)), (7, 7))[0], "d")
        for status in ("not_generated", "cut_cap", "filtered", "unsearched"):
            cls, detail, _ = oracle_diff.classify(self.row(report((1, 1), status)), (1, 1))
            self.assertEqual((cls, detail), ("a", status))
        self.assertEqual(oracle_diff.classify(self.row(report((1, 1), "shallow")), (1, 1))[0], "b")
        cls, detail, _ = oracle_diff.classify(self.row(report((1, 1), "full", 4)), (1, 1))
        self.assertEqual((cls, detail), ("c", "rank_4"))
        self.assertEqual(oracle_diff.classify(self.row(report((1, 1), "shortcut")), (1, 1))[0], "e")
        self.assertEqual(oracle_diff.classify({"raw_best": [7, 7], "moves": []}, (1, 1))[0], "e")

    def test_feature_aggregation(self):
        cases = [
            {"rapfi_report": report((1, 1), "full", 3, removed__flex3=1, dist_last1=1),
             "raw_report": report((2, 2), "full", 1, own__flex3=1, dist_last1=3)},
            {"rapfi_report": report((1, 1), "full", 2, removed__flex3=1, four_three=True),
             "raw_report": report((2, 2), "full", 1, own__flex3=1, dist_last1=5)},
            {"rapfi_report": None, "raw_report": report((2, 2), "full", 1)},
        ]
        rows = {r["feature"]: r for r in oracle_diff.aggregate_differences(cases)}
        self.assertEqual(rows["removed_flex3"]["n"], 2)
        self.assertEqual(rows["removed_flex3"]["diff"], 1.0)
        self.assertEqual(rows["own_flex3"]["ours_higher"], 2)
        self.assertEqual(rows["four_three"]["rapfi_higher"], 1)
        self.assertEqual(rows["dist_last1"]["diff"], -3.0)
        self.assertEqual(oracle_diff.aggregate_differences([]), [])


class PilotTests(unittest.TestCase):
    def write(self, directory, name, header, moves, bad):
        path = directory / "puzzles" / f"{name}.txt"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(f"# {header}\nname: {name}\ntype: avoid\nexpect: pass\nmoves: {moves}\nbad: {bad}\n",
                        encoding="utf-8")

    def test_selection_filters_and_dedupes(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = Path(tmp) / "a", Path(tmp) / "b"
            self.write(a, "p1", "mined from s.jsonl game 1 ply 2 (lost_before_horizon, Ours lost)",
                       "7,7 6,6", "8,8")
            # Same position under a different symmetry-equivalent orientation: skipped as duplicate.
            self.write(b, "p2", "mined from t.jsonl game 2 ply 2 (lost_before_horizon, Ours lost)",
                       "7,7 8,8", "6,6")
            self.write(b, "p3", "mined from t.jsonl game 3 ply 4 (allowed_vct, Ours lost)",
                       "7,7 6,6 6,8 8,6", "9,4")
            self.write(b, "p4", "mined from t.jsonl game 4 ply 4 (allowed_vcf, Ours lost)",
                       "7,7 6,6 5,5 4,4", "9,4")
            pilot = oracle_diff.select_pilot([a, b], per_class=5)
            names = sorted(it["puzzle"] for it in pilot)
            self.assertEqual(len(names), 2)
            self.assertIn("p3.txt", names)
            self.assertNotIn("p4.txt", names)
            item = next(it for it in pilot if it["puzzle"] == "p3.txt")
            self.assertEqual((item["prefix"], item["played"], item["cls"]),
                             ([(7, 7), (6, 6), (6, 8), (8, 6)], (9, 4), "allowed_vct"))

    def test_per_class_limit(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp) / "a"
            for i in range(6):
                self.write(d, f"q{i}", f"mined from s.jsonl game {i} ply 2 (allowed_vct, Ours lost)",
                           f"7,7 6,{i}", "8,8")
            self.assertEqual(len(oracle_diff.select_pilot([d], per_class=4)), 4)


class DiagnoseTests(unittest.TestCase):
    def analyzer_row(self, raw_score):
        return {"raw_best": [7, 8], "raw_best_score": raw_score, "search_depth": 9,
                "multipv": {"requested": 8, "returned": 5, "scored": 3, "scored_any": 28},
                "search": {"shortcut": "", "generated": 31, "root_cap": 28, "root_moves": 28},
                "moves": [report((7, 8), "full", 1, own__flex3=1),
                          report((5, 9), "full", 6, removed__flex3=1, dist_last1=4)]}
    def run_diag(self, raw_score):
        item = {"puzzle": "p.txt", "source": "s.jsonl", "game": 1, "ply": 3, "cls": "allowed_vct",
                "prefix": [(7, 7), (6, 6), (8, 8)], "played": (1, 1)}
        original = oracle_diff.run_analyzer
        oracle_diff.run_analyzer = lambda bot, moves, from_ply, probe, ms, **kw: self.analyzer_row(raw_score)
        try:
            with tempfile.TemporaryDirectory() as tmp:
                script = Path(tmp) / "fake_pbrain.py"
                script.write_text(FAKE_PBRAIN, encoding="utf-8")
                reader = oracle_diff.PbrainReader([sys.executable, str(script)])
                try:
                    return oracle_diff.diagnose(item, "bot", reader, 50, 50, eval_ms=50)
                finally:
                    reader.close()
        finally:
            oracle_diff.run_analyzer = original

    def test_class_c_record_and_report(self):
        result = self.run_diag(250)
        self.assertEqual((result["class"], result["detail"], result["unseen"]), ("c", "rank_6", True))
        self.assertEqual(result["rapfi_move"], [5, 9])
        self.assertEqual(result["score_gap"], 250 - 0)
        self.assertEqual(result["rapfi_values"], {"played": -34, "raw": -34, "rapfi": -34})
        self.assertFalse(result["rapfi_is_played"])
        text = oracle_diff.render_markdown([result], [{"puzzle": "x.txt", "error": "boom"}],
                                           {"rapfi_ms": 50, "bot_ms": 50})
        self.assertIn("| (c) | searched at the final depth but ranked below our choice | 1 | 1 | 0 |", text)
        self.assertIn("Annotated examples", text)
        self.assertIn("removed_flex3=1", text)
        self.assertIn("x.txt: boom", text)

    def test_visible_loss_is_split_out(self):
        result = self.run_diag(-999990)
        self.assertFalse(result["unseen"])
        text = oracle_diff.render_markdown([result], [], {"rapfi_ms": 50, "bot_ms": 50})
        self.assertIn("| (c) | searched at the final depth but ranked below our choice | 1 | 0 | 1 |", text)
        self.assertNotIn("Annotated examples", text)


if __name__ == "__main__":
    unittest.main()
