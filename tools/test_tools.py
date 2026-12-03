"""Unit and end-to-end tests for tools/renju_referee.py and tools/arena.py."""

from __future__ import annotations

import json
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

import contextlib
import io
from unittest import mock

try:
    from tools.arena import (
        DEFAULT_OPENINGS_FILE,
        REASON_CRASH,
        REASON_FIVE_IN_A_ROW,
        REASON_FORBIDDEN_BLACK,
        REASON_INVALID_MOVE,
        REASON_TIMEOUT,
        PRESETS,
        BotConfig,
        SprtConfig,
        _with_preset_args,
        build_match_schedule,
        compute_pentanomial_from_counts,
        compute_sprt_llr,
        evaluate_sprt,
        format_markdown_summary,
        format_text_summary,
        load_openings_file,
        parse_bot_move,
        play_game,
        run_match,
    )
    from tools.renju_referee import (
        BOARD_SIZE,
        OPENING_SUITE_10,
        OPENING_SUITE_26,
        ForbiddenType,
        MoveOutcome,
        RenjuBoard,
        Stone,
        check_forbidden,
        check_win,
        list_forbidden_points,
    )
    from tools.pbrain import parse_opening_arg, parse_pbrain_move, rc_to_xy
    from tools.sprt_merge import merge_shards
except ImportError:
    from arena import (  # type: ignore[no-redef]
        DEFAULT_OPENINGS_FILE,
        REASON_CRASH,
        REASON_FIVE_IN_A_ROW,
        REASON_FORBIDDEN_BLACK,
        REASON_INVALID_MOVE,
        REASON_TIMEOUT,
        PRESETS,
        BotConfig,
        SprtConfig,
        _with_preset_args,
        build_match_schedule,
        compute_pentanomial_from_counts,
        compute_sprt_llr,
        evaluate_sprt,
        format_markdown_summary,
        format_text_summary,
        load_openings_file,
        parse_bot_move,
        play_game,
        run_match,
    )
    from renju_referee import (  # type: ignore[no-redef]
        BOARD_SIZE,
        OPENING_SUITE_10,
        OPENING_SUITE_26,
        ForbiddenType,
        MoveOutcome,
        RenjuBoard,
        Stone,
        check_forbidden,
        check_win,
        list_forbidden_points,
    )
    from pbrain import parse_opening_arg, parse_pbrain_move, rc_to_xy  # type: ignore[no-redef]
    from sprt_merge import merge_shards  # type: ignore[no-redef]


def _setup_board(
    black: list[tuple[int, int]] | None = None,
    white: list[tuple[int, int]] | None = None,
) -> RenjuBoard:
    board = RenjuBoard()
    for r, c in black or []:
        board.place_raw(r, c, Stone.BLACK)
    for r, c in white or []:
        board.place_raw(r, c, Stone.WHITE)
    return board


# ---------------------------------------------------------------------------
# 1. RIF Renju Referee Tests
# ---------------------------------------------------------------------------


class TestRenjuReferee(unittest.TestCase):
    def test_black_exact_five_wins(self) -> None:
        board = _setup_board(black=[(7, 3), (7, 4), (7, 5), (7, 6)])
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.NONE)
        res = board.play(7, 7, Stone.BLACK)
        self.assertEqual(res.outcome, MoveOutcome.BLACK_WIN)
        self.assertEqual(res.winner, Stone.BLACK)

    def test_black_overline_forbidden(self) -> None:
        # 6 in a row: (7,4),(7,5),(7,6) + (7,7) + (7,8),(7,9)
        board = _setup_board(black=[(7, 4), (7, 5), (7, 6), (7, 8), (7, 9)])
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.OVERLINE)
        res = board.play(7, 7, Stone.BLACK)
        self.assertEqual(res.outcome, MoveOutcome.FORBIDDEN_BLACK)
        self.assertEqual(res.forbidden_type, ForbiddenType.OVERLINE)
        self.assertEqual(res.winner, Stone.WHITE)

    def test_black_exact_five_priority_over_overline(self) -> None:
        # Horizontal exact 5: (7,3..6) + (7,7)
        # Vertical 6-in-a-row overline: (4,7),(5,7),(6,7) + (7,7) + (8,7),(9,7)
        board = _setup_board(
            black=[
                (7, 3), (7, 4), (7, 5), (7, 6),
                (4, 7), (5, 7), (6, 7), (8, 7), (9, 7),
            ]
        )
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.NONE)
        res = board.play(7, 7, Stone.BLACK)
        self.assertEqual(res.outcome, MoveOutcome.BLACK_WIN)
        self.assertEqual(res.winner, Stone.BLACK)

    def test_black_exact_five_priority_over_double_four_and_double_three(self) -> None:
        # Horizontal exact 5: (7,3..6) + (7,7)
        # Vertical 4 + diagonal 4 through (7,7)
        board = _setup_board(
            black=[
                (7, 3), (7, 4), (7, 5), (7, 6),
                (4, 7), (5, 7), (6, 7),
                (4, 4), (5, 5), (6, 6),
            ]
        )
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.NONE)
        res = board.play(7, 7, Stone.BLACK)
        self.assertEqual(res.outcome, MoveOutcome.BLACK_WIN)

    def test_black_normal_open_four_is_legal(self) -> None:
        # .BBBB. along row 7: (7,5),(7,6),(7,8) + (7,7) -> single open four (S = {-3, +2}, dist=5)
        board = _setup_board(black=[(7, 5), (7, 6), (7, 8)])
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.NONE)
        res = board.play(7, 7, Stone.BLACK)
        self.assertEqual(res.outcome, MoveOutcome.ONGOING)

    def test_black_double_four_two_axes(self) -> None:
        # Horizontal four + vertical four meeting at (7, 7)
        board = _setup_board(
            black=[
                (7, 4), (7, 5), (7, 6),
                (4, 7), (5, 7), (6, 7),
            ]
        )
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.DOUBLE_FOUR)
        res = board.play(7, 7, Stone.BLACK)
        self.assertEqual(res.outcome, MoveOutcome.FORBIDDEN_BLACK)
        self.assertEqual(res.forbidden_type, ForbiddenType.DOUBLE_FOUR)

    def test_black_same_line_double_four_patterns(self) -> None:
        # Pattern 1: B . B [X] B . B  -> cols 4,6,[7],8,10 (S={5,9}, dist=4 != 5)
        b1 = _setup_board(black=[(7, 4), (7, 6), (7, 8), (7, 10)])
        self.assertEqual(b1.check_forbidden(7, 7), ForbiddenType.DOUBLE_FOUR)

        # Pattern 2: B B . [X] B . B B -> cols 4,5,[7],8,10,11 (S={6,9}, dist=3 != 5)
        b2 = _setup_board(black=[(7, 4), (7, 5), (7, 8), (7, 10), (7, 11)])
        self.assertEqual(b2.check_forbidden(7, 7), ForbiddenType.DOUBLE_FOUR)

        # Pattern 3: B B B . [X] . B B B -> cols 3,4,5,[7],9,10,11 (S={6,8}, dist=2 != 5)
        b3 = _setup_board(black=[(7, 3), (7, 4), (7, 5), (7, 9), (7, 10), (7, 11)])
        self.assertEqual(b3.check_forbidden(7, 7), ForbiddenType.DOUBLE_FOUR)

    def test_black_four_three_is_legal_and_unrelated_four_ignored(self) -> None:
        # 4-3 at (7,7) plus an unrelated 4 on row 0
        board = _setup_board(
            black=[
                (7, 4), (7, 5), (7, 6),  # horizontal 4 with (7,7)
                (5, 7), (6, 7),          # vertical open 3 with (7,7)
                (0, 1), (0, 2), (0, 3), (0, 4),  # unrelated 4 far away
            ]
        )
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.NONE)

        # Adding a diagonal 4 through (7,7) makes it 4-3-4 -> DOUBLE_FOUR
        board.place_raw(4, 4, Stone.BLACK)
        board.place_raw(5, 5, Stone.BLACK)
        board.place_raw(6, 6, Stone.BLACK)
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.DOUBLE_FOUR)

    def test_black_overline_blocked_three_not_counted_as_open_three(self) -> None:
        # Horizontal: B at (7,4), empty (7,5), B at (7,6), [X=(7,7)], B at (7,8) -> broken 4, NOT open 3!
        # Vertical: open 3 at (5,7),(6,7) + (7,7).
        # Must be legal (4-3, NOT 3-3)!
        board = _setup_board(
            black=[
                (7, 4), (7, 6), (7, 8),
                (5, 7), (6, 7),
            ]
        )
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.NONE)

    def test_black_single_line_open_three_is_legal(self) -> None:
        # ..BBB.. on row 7 alone: both ends make straight four, but at most 1 open three per axis!
        board = _setup_board(black=[(7, 6), (7, 8)])
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.NONE)

    def test_black_double_three_contiguous_and_broken(self) -> None:
        # Contiguous + contiguous open three at (7, 7)
        b1 = _setup_board(black=[(7, 6), (7, 8), (6, 7), (8, 7)])
        self.assertEqual(b1.check_forbidden(7, 7), ForbiddenType.DOUBLE_THREE)

        # Broken (.B.BB.) + contiguous (.BBB.) open three at (7, 7)
        b2 = _setup_board(black=[(7, 5), (7, 8), (5, 7), (6, 7)])
        self.assertEqual(b2.check_forbidden(7, 7), ForbiddenType.DOUBLE_THREE)

    def test_black_closed_three_plus_open_three_is_legal(self) -> None:
        # Horizontal closed 3: W at (7, 4), B at (7, 5), (7, 6), plus (7, 7)
        # Vertical open 3: B at (5, 7), (6, 7), plus (7, 7)
        board = _setup_board(
            black=[(7, 5), (7, 6), (5, 7), (6, 7)],
            white=[(7, 4)],
        )
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.NONE)

    def test_black_false_double_three_via_overline_and_double_four(self) -> None:
        # Broken horizontal 3 at (7,7): B at (7,5),(7,8) -> only straight-4 point is p=(7,6).
        # Vertical open 3 at (7,7): B at (5,7),(6,7).
        # Case 1: Make p=(7,6) an OVERLINE vertically -> (7,7) is a FALSE 3-3 (LEGAL).
        b_overline = _setup_board(
            black=[
                (7, 5), (7, 8),
                (5, 7), (6, 7),
                (4, 6), (5, 6), (6, 6), (8, 6), (9, 6),
            ]
        )
        self.assertEqual(b_overline.check_forbidden(7, 7), ForbiddenType.NONE)

        # Case 2: Make p=(7,6) a DOUBLE_FOUR (row 7 four + col 6 four) -> (7,7) is FALSE 3-3 (LEGAL).
        b_df = _setup_board(
            black=[
                (7, 5), (7, 8),
                (5, 7), (6, 7),
                (5, 6), (6, 6), (8, 6),
            ]
        )
        self.assertEqual(b_df.check_forbidden(7, 7), ForbiddenType.NONE)

    def test_black_partial_false_double_three_still_forbidden(self) -> None:
        # Row 7 has ..B[X]B.. at cols 6,[7],8 -> TWO completion points: p1=(7,5) and p2=(7,9).
        # Col 7 has valid open 3: (5,7),(6,7).
        # Make ONLY p1=(7,5) forbidden (DOUBLE_FOUR via col 5), leaving p2=(7,9) legal.
        board = _setup_board(
            black=[
                (7, 6), (7, 8),
                (5, 7), (6, 7),
                (5, 5), (6, 5), (8, 5),  # makes p1=(7,5) a DOUBLE_FOUR
            ]
        )
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.DOUBLE_THREE)

        # Now make p2=(7,9) ALSO forbidden (DOUBLE_FOUR via col 9) -> BOTH blocked -> LEGAL!
        board.place_raw(5, 9, Stone.BLACK)
        board.place_raw(6, 9, Stone.BLACK)
        board.place_raw(8, 9, Stone.BLACK)
        self.assertEqual(board.check_forbidden(7, 7), ForbiddenType.NONE)

    def test_white_five_and_overline_win_and_no_forbidden(self) -> None:
        # White 6-in-a-row wins!
        board = _setup_board(white=[(7, 4), (7, 5), (7, 6), (7, 8), (7, 9)])
        res = board.play(7, 7, Stone.WHITE)
        self.assertEqual(res.outcome, MoveOutcome.WHITE_WIN)
        self.assertEqual(res.winner, Stone.WHITE)
        self.assertTrue(check_win(board, 7, 7, Stone.WHITE))

        # White 3-3 and 4-4 are completely legal
        b_w33 = _setup_board(white=[(7, 6), (7, 8), (6, 7), (8, 7)])
        res_w33 = b_w33.play(7, 7, Stone.WHITE)
        self.assertEqual(res_w33.outcome, MoveOutcome.ONGOING)

    def test_list_forbidden_points_and_opening_suite(self) -> None:
        board = _setup_board(black=[(7, 6), (7, 8), (6, 7), (8, 7)])
        pts = list_forbidden_points(board)
        self.assertIn((7, 7), pts)
        # Also works when passed a raw 2D grid
        self.assertEqual(check_forbidden(board.grid, 7, 7), ForbiddenType.DOUBLE_THREE)

        # Verify OPENING_SUITE_10 has 10 valid 3-move openings starting at (7, 7)
        self.assertEqual(len(OPENING_SUITE_10), 10)
        seen_moves: set[tuple[tuple[int, int], ...]] = set()
        for op in OPENING_SUITE_10:
            self.assertEqual(len(op.moves), 3)
            self.assertEqual(op.moves[0], (7, 7))
            self.assertEqual(len(set(op.moves)), 3)
            self.assertNotIn(op.moves, seen_moves)
            seen_moves.add(op.moves)
            b = RenjuBoard()
            b.apply_opening(op.moves)
            self.assertEqual(len(b.moves), 3)
            self.assertEqual(b.next_stone, Stone.WHITE)

    def test_opening_suite_26_all_canonical_rif_openings(self) -> None:
        self.assertEqual(len(OPENING_SUITE_26), 26)
        seen_moves: set[tuple[tuple[int, int], ...]] = set()
        seen_names: set[str] = set()
        direct_move3: set[tuple[int, int]] = set()
        indirect_move3: set[tuple[int, int]] = set()

        for op in OPENING_SUITE_26:
            self.assertEqual(len(op.moves), 3)
            self.assertEqual(op.moves[0], (7, 7))
            self.assertEqual(len(set(op.moves)), 3)
            for r, c in op.moves:
                self.assertTrue(0 <= r < BOARD_SIZE and 0 <= c < BOARD_SIZE)
            self.assertNotIn(op.moves, seen_moves)
            self.assertNotIn(op.name, seen_names)
            seen_moves.add(op.moves)
            seen_names.add(op.name)

            if op.moves[1] == (6, 7):
                direct_move3.add(op.moves[2])
            elif op.moves[1] == (6, 6):
                indirect_move3.add(op.moves[2])
            else:
                self.fail(f"Unexpected Move 2 in {op.name}: {op.moves[1]}")

            b = RenjuBoard()
            b.apply_opening(op.moves)
            self.assertEqual(len(b.moves), 3)
            self.assertEqual(b.next_stone, Stone.WHITE)

        self.assertEqual(len(direct_move3), 13)
        self.assertEqual(len(indirect_move3), 13)
        # Verify canonical symmetry representatives (no mirror duplicates)
        for r, c in direct_move3:
            self.assertTrue(5 <= r <= 9 and 7 <= c <= 9)
        for r, c in indirect_move3:
            self.assertTrue(5 <= r <= c <= 9)


# ---------------------------------------------------------------------------
# 2. Inline Mock Bots & Arena End-to-End Tests
# ---------------------------------------------------------------------------

# Mock bot script supporting:
#   --opening "r1,c1;..."
#   --fmt "COMP" | "COM"
#   --mode "row_win" | "slow" | "forbidden_33" | "oob" | "crash" | "debug_blunder"
#   --debug
_MOCK_BOT_CODE = r"""
import json, sys, time

args = sys.argv[1:]
fmt = "COMP"
mode = "row_win"
debug = False
opening = ""
row_idx = 0
sleep_ms = 0

i = 0
while i < len(args):
    a = args[i]
    if a == "--fmt":
        fmt = args[i + 1]; i += 2
    elif a == "--mode":
        mode = args[i + 1]; i += 2
    elif a == "--opening":
        opening = args[i + 1]; i += 2
    elif a == "--row":
        row_idx = int(args[i + 1]); i += 2
    elif a == "--sleep-ms":
        sleep_ms = int(args[i + 1]); i += 2
    elif a == "--debug":
        debug = True; i += 1
    else:
        i += 1

board = [[0]*15 for _ in range(15)]
move_count = 0
if opening:
    for part in opening.split(";"):
        r, c = [int(x) for x in part.split(",")]
        board[r][c] = 1 if (move_count % 2 == 0) else 2
        move_count += 1

role_line = sys.stdin.readline()
if not role_line:
    sys.exit(0)
role = int(role_line.strip())
my_color = 1 if role == 0 else 2

def emit(r, c, turn_n, my_turn_idx):
    if debug:
        sys.stderr.write("non-json info line should be ignored\n")
        score = 400 if my_turn_idx == 1 else (-250 if (mode == "debug_blunder" and my_turn_idx == 2) else 50)
        payload = {
            "type": "search_metrics",
            "turn": turn_n,
            "color": "BLACK" if my_color == 1 else "WHITE",
            "move": [r, c],
            "time_ms": 12,
            "depth": 6,
            "nodes": 12000,
            "nps": 1000000,
            "candidates": 14,
            "score": score,
            "vcf": False,
            "tt_hit_rate": 0.42,
            "pv": [[r, c]],
            "top_moves": [[r, c, score]],
        }
        sys.stderr.write(json.dumps(payload) + "\n")
        sys.stderr.flush()
    if fmt == "COM":
        sys.stdout.write(f"COM: {r}, {c}\n")
    else:
        sys.stdout.write(f"COMP, {r}, {c}\n")
    sys.stdout.flush()

def pick_move(my_turn_idx):
    if mode == "slow":
        time.sleep(sleep_ms / 1000.0)
    elif mode == "crash":
        sys.stderr.write("fatal mock crash\n")
        sys.stderr.flush()
        sys.exit(2)
    elif mode == "oob":
        return (99, 99)
    elif mode == "forbidden_33" and my_color == 1:
        # Build a 3-3 at (7,7): play (7,6), (7,8), (6,7), (8,7), then (7,7)!
        seq = [(7, 6), (7, 8), (6, 7), (8, 7), (7, 7)]
        for r, c in seq:
            if board[r][c] == 0:
                return (r, c)

    # Default: place along assigned row_idx (or scan empty cells)
    for c in range(15):
        if board[row_idx][c] == 0:
            return (row_idx, c)
    for r in range(15):
        for c in range(15):
            if board[r][c] == 0:
                return (r, c)
    return (0, 0)

my_turn_idx = 0
while True:
    current_color = 1 if (move_count % 2 == 0) else 2
    if current_color == my_color:
        my_turn_idx += 1
        r, c = pick_move(my_turn_idx)
        emit(r, c, move_count + 1, my_turn_idx)
        if 0 <= r < 15 and 0 <= c < 15:
            board[r][c] = my_color
        move_count += 1
    else:
        line = sys.stdin.readline()
        if not line:
            break
        text = line.strip()
        if not text:
            continue
        sep = ":" if ":" in text else ","
        parts = text.replace(":", ",").split(",")
        r, c = int(parts[1].strip()), int(parts[2].strip())
        board[r][c] = current_color
        move_count += 1
"""


def _mock_bot(name: str, *extra_args: str) -> BotConfig:
    return BotConfig(
        executable=sys.executable,
        args=("-u", "-c", _MOCK_BOT_CODE, *extra_args),
        name=name,
    )


class TestArena(unittest.TestCase):
    def test_parse_bot_move_formats(self) -> None:
        self.assertEqual(parse_bot_move("COMP, 7, 7"), (7, 7))
        self.assertEqual(parse_bot_move("COM: 7, 7"), (7, 7))
        self.assertEqual(parse_bot_move("  com :  0 , 14 \r\n"), (0, 14))
        self.assertEqual(parse_bot_move("comp,12,3"), (12, 3))
        self.assertIsNone(parse_bot_move("PLAYER, 7, 7"))
        self.assertIsNone(parse_bot_move("ERROR: invalid"))
        self.assertIsNone(parse_bot_move("COMP, 7a, 7"))

    def test_normal_win_swap_and_com_format(self) -> None:
        # Bot A uses standard COMP, r, c; Bot B uses third-party COM: r, c.
        # In 2 swapped games on empty board, whoever plays Black completes row 0/1 first in 9 plies!
        bot_a = _mock_bot("BotA", "--fmt", "COMP", "--row", "2")
        bot_b = _mock_bot("BotB", "--fmt", "COM", "--row", "12")

        report = run_match(
            bot_a=bot_a,
            bot_b=bot_b,
            num_games=2,
            swap=True,
            opening_mode="none",
            time_limit_ms=3000,
            quiet=True,
        )
        self.assertEqual(len(report.games), 2)
        self.assertEqual(report.reason_counts[REASON_FIVE_IN_A_ROW], 2)
        # Game 1: A is Black -> A wins; Game 2: B is Black -> B wins
        self.assertEqual(report.bot_a.wins, 1)
        self.assertEqual(report.bot_b.wins, 1)
        self.assertEqual(report.bot_a.black_wins, 1)
        self.assertEqual(report.bot_b.black_wins, 1)

    def test_timeout_detection_and_clean_exit(self) -> None:
        fast = _mock_bot("Fast", "--row", "0")
        slow = _mock_bot("Slow", "--mode", "slow", "--sleep-ms", "1500", "--row", "10")

        rec = play_game(
            game_index=1,
            bot_a=slow,
            bot_b=fast,
            a_is_black=True,
            time_limit_ms=250,
        )
        self.assertEqual(rec.reason, REASON_TIMEOUT)
        self.assertEqual(rec.winner, "B")
        self.assertEqual(rec.winner_color, "WHITE")

    def test_forbidden_black_forfeit(self) -> None:
        # Black plays a 3-3 at (7, 7) on its 5th move; White plays harmlessly on row 0
        foul_black = _mock_bot("FoulBlack", "--mode", "forbidden_33")
        safe_white = _mock_bot("SafeWhite", "--row", "0")

        rec = play_game(
            game_index=1,
            bot_a=foul_black,
            bot_b=safe_white,
            a_is_black=True,
            time_limit_ms=3000,
        )
        self.assertEqual(rec.reason, REASON_FORBIDDEN_BLACK)
        self.assertEqual(rec.winner, "B")
        self.assertEqual(rec.winner_color, "WHITE")
        self.assertIn("DOUBLE_THREE", rec.detail)

    def test_invalid_move_and_crash_detection(self) -> None:
        oob = _mock_bot("OOB", "--mode", "oob")
        crasher = _mock_bot("Crasher", "--mode", "crash")
        normal = _mock_bot("Normal", "--row", "0")

        rec_oob = play_game(1, oob, normal, a_is_black=True, time_limit_ms=3000)
        self.assertEqual(rec_oob.reason, REASON_INVALID_MOVE)
        self.assertEqual(rec_oob.winner, "B")

        rec_crash = play_game(2, crasher, normal, a_is_black=True, time_limit_ms=3000)
        self.assertEqual(rec_crash.reason, REASON_CRASH)
        self.assertEqual(rec_crash.winner, "B")

    def test_opening_suite_symmetric_and_white_moves_turn_4(self) -> None:
        bot_a = _mock_bot("BotA", "--row", "0")
        bot_b = _mock_bot("BotB", "--row", "14")

        report = run_match(
            bot_a=bot_a,
            bot_b=bot_b,
            num_games=4,  # 2 openings x 2 swapped colors
            swap=True,
            opening_mode="suite",
            time_limit_ms=3000,
            quiet=True,
        )
        self.assertEqual(len(report.games), 4)
        # First pair uses OPENING_SUITE_10[0], second pair uses OPENING_SUITE_10[1]
        self.assertEqual(report.games[0].opening_name, OPENING_SUITE_10[0].name)
        self.assertEqual(report.games[1].opening_name, OPENING_SUITE_10[0].name)
        self.assertEqual(report.games[2].opening_name, OPENING_SUITE_10[1].name)
        self.assertEqual(report.games[3].opening_name, OPENING_SUITE_10[1].name)

        # Swap verified per opening
        self.assertEqual(report.games[0].black_side, "A")
        self.assertEqual(report.games[1].black_side, "B")

        # Turn 1..3 are opening moves, Turn 4 is WHITE's first real move!
        g0 = report.games[0]
        self.assertTrue(all(m.is_opening for m in g0.moves[:3]))
        self.assertFalse(g0.moves[3].is_opening)
        self.assertEqual(g0.moves[3].color, "WHITE")
        self.assertEqual(g0.moves[3].side, "B")
        # White moves first after 3-move opening, so White completes 5-in-a-row first!
        self.assertEqual(g0.reason, REASON_FIVE_IN_A_ROW)
        self.assertEqual(g0.winner_color, "WHITE")

    def test_debug_telemetry_blunder_jsonl_and_markdown(self) -> None:
        bot_a = _mock_bot("BotA", "--mode", "debug_blunder", "--row", "1", "--debug")
        bot_b = _mock_bot("BotB", "--row", "13", "--debug")

        with tempfile.TemporaryDirectory() as tmpdir:
            out_path = Path(tmpdir) / "match.jsonl"
            report = run_match(
                bot_a=bot_a,
                bot_b=bot_b,
                num_games=2,
                swap=True,
                opening_mode="none",
                time_limit_ms=3000,
                warn_ms=1800,
                out_jsonl=str(out_path),
                quiet=True,
            )

            # Telemetry aggregated
            self.assertAlmostEqual(report.bot_a.avg_depth or 0.0, 6.0)
            self.assertAlmostEqual(report.bot_a.avg_candidates or 0.0, 14.0)
            self.assertAlmostEqual(report.bot_a.avg_nps or 0.0, 1000000.0)
            self.assertGreater(len(report.games[0].blunder_turns), 0)
            self.assertEqual(report.games[0].blunder_turns[0]["delta"], -650.0)

            # JSONL written cleanly and parseable
            lines = out_path.read_text(encoding="utf-8").strip().splitlines()
            self.assertEqual(len(lines), 2)
            rec0 = json.loads(lines[0])
            self.assertEqual(rec0["reason"], REASON_FIVE_IN_A_ROW)
            self.assertIsNotNone(rec0["moves"][0]["metrics"])
            self.assertEqual(rec0["moves"][0]["metrics"]["depth"], 6)

            # Summary formatting includes key fields
            text_out = format_text_summary(report)
            md_out = format_markdown_summary(report)
            self.assertIn("ARENA SUMMARY", text_out)
            self.assertIn("Avg Depth", md_out)
            self.assertIn("`FIVE_IN_A_ROW`", md_out)

    def test_cli_entrypoint_end_to_end(self) -> None:
        arena_py = Path(__file__).resolve().parent / "arena.py"
        with tempfile.TemporaryDirectory() as tmpdir:
            bot_script = Path(tmpdir) / "mock_bot.py"
            bot_script.write_text(_MOCK_BOT_CODE, encoding="utf-8")
            out_jsonl = Path(tmpdir) / "cli_out.jsonl"

            proc = subprocess.run(
                [
                    sys.executable,
                    str(arena_py),
                    "--bot-a",
                    sys.executable,
                    "--args-a",
                    f'-u "{bot_script}" --row 0 --debug',
                    "--bot-b",
                    sys.executable,
                    "--args-b",
                    f'-u "{bot_script}" --row 14 --fmt COM --debug',
                    "--name-a",
                    "Alpha",
                    "--name-b",
                    "Beta",
                    "--games",
                    "2",
                    "--opening-suite",
                    "--time-limit-ms",
                    "3000",
                    "--warn-ms",
                    "1800",
                    "--out",
                    str(out_jsonl),
                    "--markdown",
                ],
                capture_output=True,
                text=True,
                timeout=20,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stderr)
            self.assertIn("ARENA SUMMARY: Alpha (A) vs Beta (B)", proc.stdout)
            self.assertIn("### Match Result: `Alpha` vs `Beta`", proc.stdout)
            self.assertIn("Avg NPS", proc.stdout)
            lines = out_jsonl.read_text(encoding="utf-8").strip().splitlines()
            self.assertEqual(len(lines), 2)

    def test_pentanomial_elo_ci_and_sprt_helpers(self) -> None:
        # 30 pairs: LL=2, LD=1, WL/DD=10, WD=2, WW=15 -> mean = 21.75 / 30 = 0.725
        penta = compute_pentanomial_from_counts(ll=2, ld=1, wl_dd=10, wd=2, ww=15)
        self.assertIsNotNone(penta)
        assert penta is not None
        self.assertEqual(penta.pairs, 30)
        self.assertEqual(penta.counts, (2, 1, 10, 2, 15))
        self.assertAlmostEqual(penta.mean, 0.725, places=6)
        self.assertGreater(penta.variance, 0.0)
        self.assertGreater(penta.se, 0.0)
        self.assertGreater(penta.elo, 150.0)
        self.assertLess(penta.elo_low_95, penta.elo)
        self.assertGreater(penta.elo_high_95, penta.elo)
        self.assertGreater(penta.los, 0.99)

        # Degenerate 100% wins should not raise and should report +inf Elo & LOS=1.0
        perfect = compute_pentanomial_from_counts(ll=0, ld=0, wl_dd=0, wd=0, ww=4)
        self.assertIsNotNone(perfect)
        assert perfect is not None
        self.assertTrue(math.isinf(perfect.elo) and perfect.elo > 0)
        self.assertEqual(perfect.los, 1.0)

        # SPRT boundary decisions (H1 accepted, H0 accepted, inconclusive)
        cfg = SprtConfig(elo0=0.0, elo1=35.0, alpha=0.05, beta=0.10)
        strong_win = compute_pentanomial_from_counts(ll=0, ld=0, wl_dd=20, wd=0, ww=20)
        assert strong_win is not None
        res_h1 = evaluate_sprt(strong_win, cfg)
        self.assertGreaterEqual(res_h1.llr, cfg.upper_bound)
        self.assertEqual(res_h1.decision, "H1 accepted")

        strong_loss = compute_pentanomial_from_counts(ll=20, ld=0, wl_dd=20, wd=0, ww=0)
        assert strong_loss is not None
        res_h0 = evaluate_sprt(strong_loss, cfg)
        self.assertLessEqual(res_h0.llr, cfg.lower_bound)
        self.assertEqual(res_h0.decision, "H0 accepted")

        tiny = compute_pentanomial_from_counts(ll=0, ld=0, wl_dd=2, wd=0, ww=0)
        assert tiny is not None
        res_inc = evaluate_sprt(tiny, cfg)
        self.assertEqual(res_inc.decision, "inconclusive")
        self.assertAlmostEqual(
            compute_sprt_llr(0, 0, 2, 0, 0, elo0=0.0, elo1=35.0),
            res_inc.llr,
            places=9,
        )

    def test_rif26_schedule_default_and_parallel_workers(self) -> None:
        # Default rif26 schedule without explicit --games has 52 games (26 swapped pairs)
        sched = build_match_schedule(num_games=None, swap=True, opening_mode="rif26")
        self.assertEqual(len(sched), 52)
        for pair_idx in range(26):
            a_blk_0, op_0 = sched[2 * pair_idx]
            a_blk_1, op_1 = sched[2 * pair_idx + 1]
            self.assertTrue(a_blk_0)
            self.assertFalse(a_blk_1)
            self.assertEqual(op_0, OPENING_SUITE_26[pair_idx])
            self.assertEqual(op_1, OPENING_SUITE_26[pair_idx])

        # Run 4 games (2 pairs) with opening_mode="rif26" and workers=2
        bot_a = _mock_bot("BotA", "--row", "0")
        bot_b = _mock_bot("BotB", "--row", "14")
        with tempfile.TemporaryDirectory() as tmpdir:
            out_path = Path(tmpdir) / "rif26_parallel.jsonl"
            report = run_match(
                bot_a=bot_a,
                bot_b=bot_b,
                num_games=4,
                swap=True,
                opening_mode="rif26",
                time_limit_ms=3000,
                out_jsonl=str(out_path),
                quiet=True,
                workers=2,
            )
            self.assertEqual(len(report.games), 4)
            self.assertEqual([g.game_index for g in report.games], [1, 2, 3, 4])
            self.assertEqual(report.games[0].opening_name, OPENING_SUITE_26[0].name)
            self.assertEqual(report.games[1].opening_name, OPENING_SUITE_26[0].name)
            self.assertEqual(report.games[2].opening_name, OPENING_SUITE_26[1].name)
            self.assertEqual(report.games[3].opening_name, OPENING_SUITE_26[1].name)

            self.assertIsNotNone(report.pentanomial)
            assert report.pentanomial is not None
            self.assertEqual(report.pentanomial.pairs, 2)
            self.assertEqual(report.pentanomial.wl_dd, 2)

            text_out = format_text_summary(report)
            md_out = format_markdown_summary(report)
            self.assertIn("Pentanomial", text_out)
            self.assertIn("LOS:", text_out)
            self.assertIn("**Pentanomial**", md_out)
            self.assertIn("**LOS**", md_out)

            lines = out_path.read_text(encoding="utf-8").strip().splitlines()
            self.assertEqual(len(lines), 4)
            self.assertEqual([json.loads(ln)["game_index"] for ln in lines], [1, 2, 3, 4])

    def test_sprt_early_stopping_with_parallel_workers(self) -> None:
        # Bot A always plays legally; Bot B always returns out-of-bounds -> A wins every pair (WW).
        # Use tight SPRT bounds (alpha=0.25, beta=0.25, elo1=200) so it stops well before max_games=40.
        winner_bot = _mock_bot("WinnerA", "--row", "0")
        loser_bot = _mock_bot("LoserB", "--mode", "oob")
        cfg = SprtConfig(elo0=0.0, elo1=200.0, alpha=0.25, beta=0.25)

        report = run_match(
            bot_a=winner_bot,
            bot_b=loser_bot,
            swap=True,
            opening_mode="rif26",
            time_limit_ms=3000,
            quiet=True,
            workers=2,
            sprt=cfg,
            max_games=40,
        )
        self.assertIsNotNone(report.sprt)
        assert report.sprt is not None
        self.assertEqual(report.sprt.decision, "H1 accepted")
        self.assertLess(len(report.games), 40)
        self.assertEqual(len(report.games) % 2, 0)
        text_out = format_text_summary(report)
        md_out = format_markdown_summary(report)
        self.assertIn("SPRT", text_out)
        self.assertIn("H1 accepted", text_out)
        self.assertIn("**SPRT**", md_out)
        self.assertIn("**H1 accepted**", md_out)


class TestSprtMerge(unittest.TestCase):
    @staticmethod
    def _write_shard(path: Path, pairs: list[tuple[str, str | None, str | None]]) -> Path:
        with path.open("w", encoding="utf-8") as stream:
            for pair_index, (name, first, second) in enumerate(pairs):
                for index, side, winner in ((0, "A", first), (1, "B", second)):
                    game = {
                        "game_index": 2 * pair_index + index + 1,
                        "black_side": side,
                        "opening_name": name,
                        "winner": winner,
                    }
                    stream.write(json.dumps(game) + "\n")
        return path

    def test_merge_pairs_with_shard_local_game_indices(self) -> None:
        config = SprtConfig(elo0=0, elo1=10)
        with tempfile.TemporaryDirectory() as tmpdir:
            root = Path(tmpdir)
            shard0 = self._write_shard(root / "shard-0.jsonl", [
                ("op0", "B", "B"), ("op1", "B", None), ("op2", "A", "B"),
            ])
            shard1 = self._write_shard(root / "shard-1.jsonl", [
                ("op3", "A", None), ("op4", "A", "A"), ("op5", "A", "A"),
            ])
            penta, sprt = merge_shards([shard0, shard1], config, games_per_shard=6)
        expected = compute_pentanomial_from_counts(1, 1, 1, 1, 2)
        assert expected is not None
        self.assertEqual(penta, expected)
        self.assertEqual(sprt, evaluate_sprt(expected, config))

    def test_reject_incomplete_shard(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            shard = self._write_shard(Path(tmpdir) / "shard.jsonl", [("op0", "A", "B")])
            with self.assertRaisesRegex(ValueError, "expected 4 games, found 2"):
                merge_shards([shard], SprtConfig(elo1=10), games_per_shard=4)


_FAKE_PBRAIN_CODE = r"""
import sys
row = int(sys.argv[1])
occupied = set()
in_board = False
sys.stderr.write("fake pbrain up\n")
sys.stderr.flush()
def reply():
    for x in range(15):
        if (x, row) not in occupied:
            occupied.add((x, row))
            print(f"{x},{row}", flush=True)
            return
for raw in sys.stdin:
    line = raw.strip()
    up = line.upper()
    if in_board:
        if up == "DONE":
            in_board = False
            reply()
        else:
            x, y, _f = line.split(",")
            occupied.add((int(x), int(y)))
    elif up.startswith("START"):
        print("OK", flush=True)
    elif up.startswith("INFO"):
        if "rule" in line and line.split()[-1] != "4":
            print("ERROR bad rule", flush=True)
    elif up == "BEGIN":
        reply()
    elif up == "BOARD":
        in_board = True
    elif up.startswith("TURN"):
        x, y = line.split()[1].split(",")
        occupied.add((int(x), int(y)))
        reply()
    elif up == "END":
        break
"""


def _fake_pbrain(name: str, row: int) -> BotConfig:
    return BotConfig(
        executable=sys.executable,
        args=("-u", "-c", _FAKE_PBRAIN_CODE, str(row)),
        name=name,
        protocol="pbrain",
    )


class TestPbrain(unittest.TestCase):
    def test_coordinate_conversion_and_opening_parse(self) -> None:
        self.assertEqual(parse_pbrain_move("3,10"), (10, 3))  # x=col, y=row
        self.assertEqual(rc_to_xy(10, 3), (3, 10))
        self.assertIsNone(parse_pbrain_move("MESSAGE hi"))
        self.assertEqual(parse_opening_arg("7,7;6,8;8,9"), [(7, 7), (6, 8), (8, 9)])
        self.assertEqual(parse_opening_arg(None), [])

    def test_pbrain_vs_stdin_bot_with_and_without_opening(self) -> None:
        for mode in ("none", "suite"):
            report = run_match(
                bot_a=_fake_pbrain("Pb", 2),
                bot_b=_mock_bot("Mock", "--row", "12"),
                num_games=2,
                swap=True,
                opening_mode=mode,
                time_limit_ms=3000,
                quiet=True,
            )
            self.assertEqual(len(report.games), 2, mode)
            for g in report.games:
                self.assertEqual(g.reason, REASON_FIVE_IN_A_ROW, f"{mode}: {g.detail}")
            self.assertGreaterEqual(report.bot_a.wins, 1, mode)  # pbrain wins whenever it moves first

    def test_presets_inject_nodes_and_defaults(self) -> None:
        self.assertEqual(
            _with_preset_args((), "stdin", 5000, "stc"),
            (
                "--time-ms", "20000", "--soft-time-ms", "20000",
                "--threads", "1", "--no-ponder", "--nodes", "5000",
            ),
        )
        self.assertEqual(_with_preset_args(("--nodes", "9"), "stdin", 5000, None), ("--nodes", "9"))
        self.assertEqual(_with_preset_args((), "pbrain", 5000, "stc"), ())
        self.assertTrue(PRESETS["stc"]["nodes"] > 0 and PRESETS["stc"]["sprt"])
        self.assertEqual(PRESETS["ltc"]["time_limit_ms"], 2000)
        self.assertEqual(PRESETS["stc"]["opening_mode"], "file")
        self.assertEqual(PRESETS["stc"]["openings_file"], DEFAULT_OPENINGS_FILE)
        self.assertEqual(PRESETS["ltc"]["opening_mode"], "file")
        self.assertEqual(PRESETS["ltc"]["openings_file"], DEFAULT_OPENINGS_FILE)


class TestOpeningsFileAndGenerator(unittest.TestCase):
    def test_load_openings_file_and_non_repeating_schedule(self) -> None:
        with tempfile.TemporaryDirectory() as tmpdir:
            op_file = Path(tmpdir) / "custom.txt"
            op_file.write_text(
                "# comment line\n"
                "\n"
                "7,7;6,7;5,7;6,6\n"
                "Named-5 7,7;6,6;5,5;6,7;8,8\n"
                "7,7;6,7;6,8;7,8;8,9;5,6\n",
                encoding="utf-8",
            )
            openings = load_openings_file(op_file)
            self.assertEqual(len(openings), 3)
            self.assertEqual(openings[0].name, "OP-0001")
            self.assertEqual(len(openings[0].moves), 4)
            self.assertEqual(openings[1].name, "Named-5")
            self.assertEqual(len(openings[1].moves), 5)
            self.assertEqual(openings[2].name, "OP-0003")
            self.assertEqual(len(openings[2].moves), 6)

            sched = build_match_schedule(
                num_games=6, swap=True, opening_mode="file", openings=openings
            )
            self.assertEqual(len(sched), 6)
            for pair_idx in range(3):
                a_blk_0, op_0 = sched[2 * pair_idx]
                a_blk_1, op_1 = sched[2 * pair_idx + 1]
                self.assertTrue(a_blk_0)
                self.assertFalse(a_blk_1)
                self.assertEqual(op_0, openings[pair_idx])
                self.assertEqual(op_1, openings[pair_idx])

            # End-to-end match with 4-ply (Black to move) and 5-ply (White to move) openings
            bot_a = _mock_bot("BotA", "--row", "0")
            bot_b = _mock_bot("BotB", "--row", "14")
            report = run_match(
                bot_a=bot_a,
                bot_b=bot_b,
                num_games=4,
                swap=True,
                opening_mode="file",
                openings_file=str(op_file),
                time_limit_ms=3000,
                quiet=True,
            )
            self.assertEqual(len(report.games), 4)
            # Pair 1: 4-ply opening -> Turn 5 is BLACK (A in game 1, B in game 2)
            self.assertEqual(report.games[0].opening_name, "OP-0001")
            self.assertEqual(report.games[0].moves[4].color, "BLACK")
            self.assertEqual(report.games[1].opening_name, "OP-0001")
            # Pair 2: 5-ply opening -> Turn 6 is WHITE
            self.assertEqual(report.games[2].opening_name, "Named-5")
            self.assertEqual(report.games[2].moves[5].color, "WHITE")
            self.assertEqual(report.games[3].opening_name, "Named-5")

    def test_opening_offsets_partition_color_swapped_pairs(self) -> None:
        openings = OPENING_SUITE_10
        pair_count = 3
        seen = set()
        for shard_index in range(3):
            schedule = build_match_schedule(
                pair_count * 2, True, "file", openings,
                opening_offset=shard_index * pair_count,
            )
            for first, second in zip(schedule[::2], schedule[1::2]):
                self.assertEqual(second, (False, first[1]))
                self.assertTrue(first[0])
                self.assertNotIn(first[1], seen)
                seen.add(first[1])
        self.assertEqual(seen, set(openings[:9]))
        with self.assertRaisesRegex(ValueError, "exceed"):
            build_match_schedule(6, True, "file", openings, opening_offset=9)

    def test_cli_openings_file_and_rif26_override(self) -> None:
        arena_py = Path(__file__).resolve().parent / "arena.py"
        with tempfile.TemporaryDirectory() as tmpdir:
            bot_script = Path(tmpdir) / "mock_bot.py"
            bot_script.write_text(_MOCK_BOT_CODE, encoding="utf-8")
            op_file = Path(tmpdir) / "ops.txt"
            op_file.write_text(
                "7,7;6,7;5,7;6,6\n"
                "7,7;6,6;5,5;6,7;8,8\n",
                encoding="utf-8",
            )
            proc = subprocess.run(
                [
                    sys.executable,
                    str(arena_py),
                    "--bot-a",
                    sys.executable,
                    "--args-a",
                    f'-u "{bot_script}" --row 0',
                    "--bot-b",
                    sys.executable,
                    "--args-b",
                    f'-u "{bot_script}" --row 14',
                    "--games",
                    "4",
                    "--openings-file",
                    str(op_file),
                    "--time-limit-ms",
                    "3000",
                    "--quiet",
                ],
                capture_output=True,
                text=True,
                timeout=20,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, msg=proc.stderr)
            self.assertIn("Opening=file", proc.stdout)

    def test_generator_four_filter_and_balanced_book(self) -> None:
        from tools.openings.generate_openings import (
            MAX_OPENING_MOVES,
            MIN_OPENING_MOVES,
            canonical_position_key,
            has_any_four_or_immediate_win,
        )

        # Board with a Black broken four (7,4),(7,5),(7,7),(7,8) must be detected
        b_four = _setup_board(black=[(7, 4), (7, 5), (7, 7), (7, 8)])
        b_four.moves = [(7, 4, Stone.BLACK), (7, 5, Stone.BLACK), (7, 7, Stone.BLACK), (7, 8, Stone.BLACK)]
        self.assertTrue(has_any_four_or_immediate_win(b_four))

        # Board with only an open three has no four
        b_three = _setup_board(black=[(7, 5), (7, 6), (7, 7)], white=[(6, 6), (8, 8)])
        b_three.moves = [
            (7, 5, Stone.BLACK),
            (6, 6, Stone.WHITE),
            (7, 6, Stone.BLACK),
            (8, 8, Stone.WHITE),
            (7, 7, Stone.BLACK),
        ]
        self.assertFalse(has_any_four_or_immediate_win(b_three))

        # Verify committed balanced.txt meets all constraints
        balanced_path = Path(DEFAULT_OPENINGS_FILE)
        self.assertTrue(balanced_path.is_file(), f"Missing {balanced_path}")
        openings = load_openings_file(balanced_path)
        self.assertGreaterEqual(len(openings), 1000)

        seen_keys: set[tuple] = set()
        for op in openings:
            self.assertTrue(
                MIN_OPENING_MOVES <= len(op.moves) <= MAX_OPENING_MOVES,
                f"{op.name} has length {len(op.moves)}",
            )
            key = canonical_position_key(op.moves)
            self.assertNotIn(key, seen_keys, f"Duplicate canonical position at {op.name}")
            seen_keys.add(key)

            board = RenjuBoard()
            for r, c in op.moves:
                res = board.play(r, c)
                self.assertEqual(
                    res.outcome,
                    MoveOutcome.ONGOING,
                    f"{op.name} failed on ({r},{c}): {res}",
                )
            self.assertFalse(
                has_any_four_or_immediate_win(board),
                f"{op.name} contains a four or immediate win",
            )


class TestBridgeModule(unittest.TestCase):
    def test_bridge_import_status_and_ko_errors(self) -> None:
        from tools.bridge import RemoteBridge, STATUS_LABELS, _format_ko_error

        self.assertEqual(STATUS_LABELS["connecting"], "연결 중")
        self.assertEqual(STATUS_LABELS["waiting"], "대기")
        self.assertEqual(STATUS_LABELS["playing"], "대국 중")
        self.assertEqual(STATUS_LABELS["error"], "오류")

        self.assertIn("찾을 수 없습니다", _format_ko_error(404, "Room 'ABCD' not found.", "ABCD"))
        self.assertIn("가득 찼거나", _format_ko_error(409, "Room is full", "ABCD"))
        self.assertIn("연결할 수 없습니다", _format_ko_error(None, "connection refused", "ABCD"))

        events: list[dict] = []
        bridge = RemoteBridge(
            server_url="http://127.0.0.1:9999",
            room_code="ab12",
            bot_executable="omok_bot.exe",
            bot_args=["--level", "2"],
            bot_name="TestBot",
            quiet=True,
            on_status=events.append,
        )
        snap = bridge.status_snapshot()
        self.assertEqual(snap["status"], "idle")
        self.assertEqual(snap["room_code"], "AB12")
        self.assertEqual(snap["bot_name"], "TestBot")

        bridge._set_status("connecting", "방 AB12에 연결 중...")
        self.assertEqual(len(events), 1)
        self.assertEqual(events[0]["status"], "connecting")
        self.assertEqual(events[0]["status_label"], "연결 중")


class TestCloudflareTunnelUnit(unittest.TestCase):
    def test_parse_tunnel_url_from_fake_stderr(self) -> None:
        from tools.launcher.tunnel import parse_tunnel_url_from_line, parse_tunnel_url_from_text

        fake_stderr = "\n".join(
            [
                "2026-12-02T03:00:00Z INF Thank you for trying Cloudflare Tunnel.",
                "2026-12-02T03:00:01Z INF Requesting new quick Tunnel on trycloudflare.com...",
                "2026-12-02T03:00:03Z INF +--------------------------------------------------------------------------------------------+",
                "2026-12-02T03:00:03Z INF |  Your quick Tunnel has been created! Visit it at (it may take some time to be reachable):  |",
                "2026-12-02T03:00:03Z INF |  https://warm-maple-omok-42.trycloudflare.com                                              |",
                "2026-12-02T03:00:03Z INF +--------------------------------------------------------------------------------------------+",
            ]
        )
        self.assertIsNone(parse_tunnel_url_from_line("INF Requesting new quick Tunnel on trycloudflare.com..."))
        self.assertEqual(
            parse_tunnel_url_from_text(fake_stderr),
            "https://warm-maple-omok-42.trycloudflare.com",
        )
        self.assertIsNone(parse_tunnel_url_from_text("http://not-https.trycloudflare.com\nhttps://evil.example.com"))

    def test_verify_pe_executable(self) -> None:
        import struct
        from tools.launcher.tunnel import verify_pe_executable

        with tempfile.TemporaryDirectory() as td:
            valid_pe = Path(td) / "valid.exe"
            buf = bytearray(2048)
            buf[0:2] = b"MZ"
            struct.pack_into("<I", buf, 0x3C, 0x80)
            buf[0x80:0x84] = b"PE\x00\x00"
            struct.pack_into("<H", buf, 0x84, 0x8664)  # AMD64
            valid_pe.write_bytes(bytes(buf))

            ok, err = verify_pe_executable(valid_pe, min_bytes=1024)
            self.assertTrue(ok, err)

            # Too small fails
            ok_small, err_small = verify_pe_executable(valid_pe, min_bytes=4096)
            self.assertFalse(ok_small)
            self.assertIn("크기", err_small)

            # HTML error page fails MZ check
            html_file = Path(td) / "bad.exe"
            html_file.write_bytes(b"<html><body>404 Not Found</body></html>" + b" " * 2048)
            ok_html, err_html = verify_pe_executable(html_file, min_bytes=1024)
            self.assertFalse(ok_html)
            self.assertIn("MZ", err_html)

            # Corrupt PE signature fails
            bad_pe = Path(td) / "bad_pe.exe"
            buf2 = bytearray(buf)
            buf2[0x80:0x84] = b"NOPE"
            bad_pe.write_bytes(bytes(buf2))
            ok_pe, err_pe = verify_pe_executable(bad_pe, min_bytes=1024)
            self.assertFalse(ok_pe)
            self.assertIn("PE", err_pe)

    def test_classify_tunnel_error_korean_messages(self) -> None:
        from tools.launcher.tunnel import classify_tunnel_error

        code_fw, msg_fw = classify_tunnel_error(
            ["ERR failed to request quick tunnel: dial tcp 198.41.192.7:443: i/o timeout"],
            1,
            timed_out=False,
        )
        self.assertEqual(code_fw, "firewall_blocked")
        self.assertIn("방화벽", msg_fw)

        code_to, msg_to = classify_tunnel_error([], None, timed_out=True)
        self.assertEqual(code_to, "firewall_blocked")
        self.assertIn("방화벽", msg_to)

        code_st, msg_st = classify_tunnel_error(["unknown fatal error"], 1, timed_out=False)
        self.assertEqual(code_st, "start_failed")
        self.assertIn("시작에 실패", msg_st)

    def test_ip_token_bucket_limiter(self) -> None:
        from tools.server.app import IPTokenBucketLimiter

        limiter = IPTokenBucketLimiter(capacity=3.0, refill_rate=1.0)
        t0 = 100.0
        self.assertEqual(limiter.allow("203.0.113.1", now=t0)[0], True)
        self.assertEqual(limiter.allow("203.0.113.1", now=t0)[0], True)
        self.assertEqual(limiter.allow("203.0.113.1", now=t0)[0], True)
        ok, retry = limiter.allow("203.0.113.1", now=t0)
        self.assertFalse(ok)
        self.assertGreater(retry, 0.0)
        # Different IP is independent
        self.assertTrue(limiter.allow("203.0.113.2", now=t0)[0])
        # After 1.1s refill, 1 token is available again
        self.assertTrue(limiter.allow("203.0.113.1", now=t0 + 1.1)[0])

    def test_download_cleans_up_partial_tmp_file_on_failure(self) -> None:
        import io
        import threading
        from unittest import mock
        from tools.launcher.tunnel import CloudflareTunnelManager

        with tempfile.TemporaryDirectory() as td:
            bin_path = Path(td) / "cloudflared.exe"
            tmp_path = bin_path.with_suffix(".download.exe")
            mgr = CloudflareTunnelManager(binary_path=bin_path)

            class TruncatedResp:
                def __init__(self) -> None:
                    self.headers = {"Content-Length": "100"}
                    self._buf = io.BytesIO(b"short")

                def read(self, n: int = -1) -> bytes:
                    return self._buf.read(n)

                def __enter__(self):
                    return self

                def __exit__(self, *args):
                    return False

            stop_ev = threading.Event()
            with mock.patch("urllib.request.urlopen", return_value=TruncatedResp()):
                ok = mgr._ensure_binary(stop_ev)
            self.assertFalse(ok)
            self.assertFalse(tmp_path.exists())

    def test_arena_bot_supports_checks_returncode(self) -> None:
        from tools.arena import _FLAG_SUPPORT, _bot_supports

        with tempfile.TemporaryDirectory() as td:
            # A script that exits 1 with "unrecognized flag" (NOT "unknown option") must return False.
            bad_bot = Path(td) / "bad_flag_bot.cmd"
            bad_bot.write_text("@echo unrecognized flag >&2\r\n@exit /b 1\r\n", encoding="utf-8")
            ok_bot = Path(td) / "ok_flag_bot.cmd"
            ok_bot.write_text("@exit /b 0\r\n", encoding="utf-8")
            _FLAG_SUPPORT.pop((str(bad_bot), "--threads"), None)
            _FLAG_SUPPORT.pop((str(ok_bot), "--threads"), None)
            self.assertFalse(_bot_supports(str(bad_bot), ("--threads", "1")))
            self.assertTrue(_bot_supports(str(ok_bot), ("--threads", "1")))


class TestReview(unittest.TestCase):
    def test_ep_classification_boundaries_and_accuracy(self):
        from tools.review import score_to_ep, classify_loss, accuracy
        self.assertEqual(score_to_ep(0), .5)
        self.assertEqual(score_to_ep(999981), 1)
        self.assertEqual(score_to_ep(-999981), 0)
        for boundary, name, after in [(0, 'best', 'excellent'), (.02, 'excellent', 'good'), (.05, 'good', 'inaccuracy'), (.1, 'inaccuracy', 'mistake'), (.2, 'mistake', 'blunder')]:
            self.assertEqual(classify_loss(boundary), name)
            self.assertEqual(classify_loss(boundary + 1e-8), after)
        self.assertEqual(accuracy([0, 0]), 100)
        self.assertAlmostEqual(accuracy([.1, .1]), 60.7)
        self.assertLess(accuracy([1]), 1)

    def test_review_overlays_and_perspective(self):
        from tools.review import review_move
        row = dict(ply=0, side='W', played=[7,7], best=[7,8], top=[], score_before=0, score_played=0, forced='none', book=False)
        self.assertEqual(review_move(row)['black_ep'], .5)
        self.assertEqual(review_move(dict(row, played_allows_forced_loss=True))['classification'], 'forced_blunder')
        self.assertEqual(review_move(dict(row, played_missed_forced_win=True))['classification'], 'miss')
        self.assertEqual(review_move(dict(row, book=True))['classification'], 'book')
        self.assertEqual(review_move(dict(row, played=[7,8], score_before=3000, top=[{'score':3000},{'score':-3000}]))['classification'], 'great')
        self.assertNotEqual(review_move(dict(row, forced='loss', score_before=-999999, played_allows_forced_loss=True))['classification'], 'forced_blunder')
        # A forbidden move in an otherwise playable position incurs expected-point loss.
        fbd = review_move(dict(
            row, side='B', played=[7, 6], best=[7, 9], score_before=1850, score_played=-999999,
            forced='none', played_allows_forced_loss=True, forbidden=True,
        ))
        self.assertEqual(fbd['classification'], 'forced_blunder')
        self.assertEqual(fbd['explanation'], '렌주 금수 반칙패')
        self.assertGreater(fbd['ep_loss'], 0.5)

    def test_refuted_shortlist_is_not_a_proved_loss(self):
        from tools.review import review_move, summarize
        row = dict(side="B", played=[7, 7], best=[7, 7], score_before=2500, score_played=-999998,
                   played_allows_forced_loss=True, forced="no_alternative")
        uncertain = review_move(row)
        proved = review_move(dict(row, forced="loss"))
        self.assertEqual(uncertain["classification"], "unverified")
        self.assertIsNone(uncertain["ep_loss"])
        self.assertEqual(uncertain["ep_played"], 0)
        self.assertNotEqual(uncertain["explanation"], proved["explanation"])
        self.assertEqual(proved["ep_loss"], 0)
        mistake = review_move(dict(row, forced="none", best=[7, 8]))
        self.assertEqual(summarize([mistake, uncertain])["B"]["accuracy"],
                         summarize([mistake])["B"]["accuracy"])

    def test_explanations_use_plain_words_not_percent_points(self):
        from tools.review import review_move
        row = dict(side="B", played=[7, 7], best=[7, 8], score_before=0, forbidden=False)
        big = review_move(dict(row, score_played=-6000, forced="none"))
        small = review_move(dict(row, score_played=-60, forced="none"))
        same = review_move(dict(row, played=[7, 8], score_played=0, forced="none"))
        for item in (big, small, same):
            self.assertNotIn("%p", item["explanation"])
        self.assertEqual(big["explanation"], "형세가 많이 나빠졌어요")
        self.assertEqual(small["explanation"], "최선수와 거의 차이가 없어요")
        self.assertEqual(same["explanation"], "엔진도 같은 자리를 골랐어요")

    def test_display_calibration_uses_completed_records(self):
        from tools.review import calibrate, score_to_ep
        with tempfile.TemporaryDirectory() as td:
            path = Path(td)
            (path/'games.jsonl').write_text(json.dumps({'winner_color':'BLACK', 'moves':[{'color':'BLACK','metrics':{'score':1000}}, {'color':'WHITE','metrics':{'score':-1000}}]})+'\n', encoding='utf-8')
            result = calibrate(path, path/'calibration.json')
            self.assertEqual(result['samples'], 2)
            self.assertGreater(score_to_ep(1000, result['scale']), .5)

    def test_terminal_timeout_marker_is_not_analyzed_as_a_ply(self):
        from tools.review import validate_moves
        moves = [[7, 7], [6, 6], [-1, -1]]
        self.assertEqual(validate_moves(moves), [[7, 7], [6, 6]])
        self.assertEqual(moves[-1], [-1, -1])  # The caller's game record is unchanged.
        self.assertEqual(validate_moves([[-1, -1]]), [])
        for invalid in ([[-1, -1], [7, 7]], [[7, 7], [-1, 0]], [[-1., -1.]]):
            with self.assertRaises(ValueError):
                validate_moves(invalid)

    def test_real_review_is_byte_identical_across_workers_and_cache_states(self):
        from tools.review import ReviewJobs

        root = Path(__file__).resolve().parent.parent
        candidates = [root / "build" / config / name for config in ("release", "debug")
                      for name in ("omok_bot.exe", "omok_bot")]
        engine = next((p for p in candidates if p.is_file()), None)
        if engine is None:
            self.skipTest("Build omok_bot first to exercise real review processes")

        class SmallReview(ReviewJobs):
            ANALYZE_ARGS = ("--analyze", "--nodes", "4000", "--threads", "1", "--multipv", "3")

        def finish(jobs, job):
            deadline = time.monotonic() + 10
            while job["status"] == "running" and time.monotonic() < deadline:
                time.sleep(.01)
                job = jobs.get(job["id"])
            self.assertEqual(job["status"], "done", job)
            return json.dumps([job["moves"], job["summary"]], ensure_ascii=False).encode()

        for record in (
            [[7, 7], [8, 8], [7, 9], [7, 5], [6, 9], [8, 9], [7, 8]],
            [[7, 7], [6, 6], [5, 7], [6, 7], [6, 8], [8, 6], [4, 6], [7, 9]],
            [[7, 7], [9, 7], [6, 8], [8, 7], [5, 9], [7, 8], [4, 10], [8, 5], [3, 11]],
        ):
            with self.subTest(record=record):
                reference = None
                for workers in (1, 2, 6):
                    with mock.patch("tools.review.available_cores", return_value=workers + 1):
                        jobs = SmallReview([str(engine)])
                    try:
                        # Prewarm a prefix for one of the parallel versions; others are cold.
                        if workers == 2:
                            jobs.preanalyze("game", record[:3])
                            with jobs.cv:
                                self.assertTrue(jobs.cv.wait_for(lambda: len(jobs._cache) == 3, timeout=10))
                        job = jobs.start([*record, [-1, -1]])
                        self.assertEqual(job["total"], len(record))
                        if workers == 2:
                            self.assertEqual(job["completed"], 3)
                        result = finish(jobs, job)
                        if reference is None:
                            reference = result
                        self.assertEqual(reference, result)
                        cached = jobs.start(record)
                        self.assertEqual(cached["status"], "done")
                        self.assertEqual(reference, finish(jobs, cached))
                    finally:
                        jobs.shutdown()


class TestLadderCalibration(unittest.TestCase):
    def test_interpolation_and_equal_spaced_levels(self) -> None:
        from tools.ladder import (
            interpolate_elo_for_strength,
            interpolate_strength_for_elo,
            select_equal_spaced_levels,
        )

        pts = [
            {"strength": 0, "elo": 0.0},
            {"strength": 50, "elo": 600.0},
            {"strength": 100, "elo": 1600.0},
        ]
        self.assertEqual(interpolate_elo_for_strength(pts, 0), 0)
        self.assertEqual(interpolate_elo_for_strength(pts, 25), 300)
        self.assertEqual(interpolate_elo_for_strength(pts, 100), 1600)
        self.assertEqual(interpolate_strength_for_elo(pts, 400.0), 33)
        self.assertEqual(interpolate_strength_for_elo(pts, 1200.0), 80)

        levels = select_equal_spaced_levels(pts, count=5)
        self.assertEqual([lv["level"] for lv in levels], [1, 2, 3, 4, 5])
        self.assertEqual(levels[0]["strength"], 0)
        self.assertEqual(levels[-1]["strength"], 100)
        self.assertTrue(all(levels[i]["strength"] < levels[i + 1]["strength"] for i in range(4)))


class FakeAnalyzer:
    """Canned engine: verdicts depend on the canonical position, so rotated games agree."""

    def __init__(self, losing=None, dead=(), all_losing=(), dead_shallow=(), override=None, fail=None):
        from tools import mine_losses as ml
        self.ml = ml
        self.losing = losing or {}  # (position key, canonical move) -> (reply_kind, reply_len)
        self.dead = set(dead)  # position keys where the side to move is already lost
        # Position keys that look lost only to a shallow search (ms <= 100); deep verification disagrees.
        self.dead_shallow = set(dead_shallow)
        # Position keys where every move allows a forced loss, but only the deep search sees it.
        self.all_losing = set(all_losing)
        self.override = override  # (prefix, played, ms) -> dict merged over the canned row
        self.fail = fail  # exception raised by every call
        self.calls = []

    def _row(self, prefix, played, ms):
        occupied = set(prefix) | {played}
        key = self.ml.position_key(prefix)
        kind = self.losing.get((key, self.ml.canonical_move(prefix, played)))
        best = next(((r, c) for r in range(15) for c in range(15) if (r, c) not in occupied
                     and (key, self.ml.canonical_move(prefix, (r, c))) not in self.losing), played)
        dead = key in self.dead or (key in self.dead_shallow and ms <= 100)
        allows = dead or kind is not None or (key in self.all_losing and ms > 100)
        row = {
            "ply": len(prefix), "side": "B" if len(prefix) % 2 == 0 else "W", "played": list(played),
            "best": list(best), "top": [{"move": list(best), "score": 50}], "pv": [list(best)],
            "score_before": -999990 if dead else 50, "score_played": -999990 if allows else 40,
            "forced": "loss" if dead else "none", "forced_len": 2 if dead else 0,
            "played_allows_forced_loss": allows, "played_missed_forced_win": False,
            "reply_kind": (kind[0] if kind else "none"), "reply_len": (kind[1] if kind else 0),
            "forbidden": False, "book": False,
        }
        if self.override:
            row.update(self.override(prefix, played, ms))
        return row

    def __call__(self, moves, *, ms, from_ply=0, side=None):
        if self.fail:
            raise self.fail
        self.calls.append({"moves": list(moves), "ms": ms, "from_ply": from_ply, "side": side})
        rows = []
        for ply in range(from_ply, len(moves)):
            if side and (ply % 2 == 0) != (side == "B"):
                continue
            rows.append(self._row(moves[:ply], moves[ply], ms))
        return rows


def _mining_game(moves, index=1, reason="FIVE_IN_A_ROW", winner="WHITE", extra=None):
    game = {"game_index": index, "black": "Ours", "white": "Rapfi", "winner_color": winner,
            "reason": reason, "detail": "", "moves": [
                {"row": r, "col": c, "is_opening": i < 3} for i, (r, c) in enumerate(moves)]}
    game.update(extra or {})
    return game


MINING_MOVES = [(7, 7), (7, 8), (8, 8), (6, 7), (9, 9), (6, 9), (5, 5), (10, 10), (4, 4), (3, 3), (11, 11), (12, 12)]


class TestRapfiReport(unittest.TestCase):
    def test_partial_shards_and_abnormal_endings(self):
        from tools import rapfi_report

        def game(index, black, winner, reason="FIVE_IN_A_ROW"):
            return {"game_index": index, "black_side": black, "winner": winner, "opening_name": "OP-1",
                    "reason": reason}

        with tempfile.TemporaryDirectory() as tmp:
            good = Path(tmp) / "good.jsonl"
            good.write_text("\n".join(json.dumps(g) for g in [
                game(1, "A", "A"), game(2, "B", "B", "TIMEOUT"), game(3, "A", None), game(4, "B", "A")]) + "\n",
                encoding="utf-8")
            bad = Path(tmp) / "bad.jsonl"
            bad.write_text("not json\n", encoding="utf-8")
            summary = rapfi_report.summarize([good, bad, Path(tmp) / "missing.jsonl"])
            self.assertEqual(len(summary["skipped"]), 2)
            row = rapfi_report.format_row(100, summary)
            self.assertTrue(row.startswith("| 100 | 4 | 2-1-1 | 62.5% | "))
            self.assertTrue(row.endswith("| 1 | 0 | 0 | 0 |"))


class TestMineLosses(unittest.TestCase):
    def setUp(self):
        from tools import mine_losses as ml
        self.ml = ml

    def _losing_fake(self):
        ml = self.ml
        key6 = ml.position_key(MINING_MOVES[:6])
        dead = [ml.position_key(MINING_MOVES[:n]) for n in (8, 10)]
        return FakeAnalyzer({(key6, ml.canonical_move(MINING_MOVES[:6], (5, 5))): ("vct", 5)}, dead=dead)

    def test_decisive_ply_class_and_puzzle(self):
        fake = self._losing_fake()
        result = self.ml.mine([("a.jsonl", _mining_game(MINING_MOVES))], fake, side="Ours",
                              analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual(result["lost_games"], 1)
        (cand,) = result["candidates"]
        self.assertEqual((cand["class"], cand["ply"], cand["verified"], cand["emitted"]), ("allowed_vct", 6, True, True))
        (puzzle,) = result["puzzles"]
        self.assertEqual(puzzle["kind"], "avoid")
        self.assertEqual(puzzle["prefix"], MINING_MOVES[:6])
        self.assertEqual(puzzle["extra"], {"bad": [(5, 5)]})
        self.assertLessEqual(len(puzzle["name"]), 25)
        # Winner's final move is dropped, opening plies are never analyzed, deep calls use verify_ms.
        first = fake.calls[0]
        self.assertEqual((len(first["moves"]), first["from_ply"], first["side"], first["ms"]), (11, 3, "B", 100))
        self.assertTrue(all(len(c["moves"]) <= 11 for c in fake.calls))
        self.assertTrue(any(c["ms"] == 900 for c in fake.calls[1:]))

    def test_step_back_when_first_proof_is_already_lost(self):
        ml = self.ml
        dead = [ml.position_key(MINING_MOVES[:n]) for n in (6, 8, 10)]
        result = ml.mine([("a.jsonl", _mining_game(MINING_MOVES))], FakeAnalyzer(dead=dead),
                         analyze_ms=100, verify_ms=900, jobs=1)
        (cand,) = result["candidates"]
        self.assertEqual((cand["class"], cand["ply"], cand["emitted"]), ("lost_before_horizon", 4, True))
        self.assertEqual(result["puzzles"][0]["extra"], {"bad": [(9, 9)]})
        # No surviving alternative at the earlier ply: listed, not emitted.
        both = dead + [ml.position_key(MINING_MOVES[:4])]
        result = ml.mine([("a.jsonl", _mining_game(MINING_MOVES))],
                         FakeAnalyzer(dead=dead, all_losing=[both[-1]]), analyze_ms=100, verify_ms=900, jobs=1)
        (cand,) = result["candidates"]
        self.assertEqual((cand["class"], cand["verified"], cand["emitted"]), ("lost_before_horizon", False, False))
        self.assertEqual(result["puzzles"], [])

    def test_sanitizing_and_bug_signals(self):
        ml = self.ml
        game = _mining_game(MINING_MOVES)
        game["moves"].insert(5, {"row": -1, "col": -1, "is_opening": False})
        moves, opening = ml.sanitize(game)
        self.assertEqual((moves, opening), (MINING_MOVES[:11], 3))
        self.assertEqual(ml.safe_text("C:\\path\\to\\x\ny#z"), "C__path_to_x_y_z")
        crash = _mining_game(MINING_MOVES[:8], index=2, reason="TIMEOUT", extra={"detail": "slow"})
        crash["moves"].append({"row": -1, "col": -1, "is_opening": False})
        fake = self._losing_fake()
        result = ml.mine([("a.jsonl", crash), ("a.jsonl", _mining_game(MINING_MOVES, 3, winner="BLACK"))],
                         fake, side="Ours", analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual([b["reason"] for b in result["bugs"]], ["TIMEOUT"])
        self.assertEqual(result["lost_games"], 0)  # a win for Ours is not mined
        self.assertEqual(fake.calls, [])

    def test_rotated_duplicate_and_existing_puzzle_dedupe(self):
        ml = self.ml
        rotated = [ml.transform_point(r, c, 5) for r, c in MINING_MOVES]
        games = [("a.jsonl", _mining_game(MINING_MOVES, 1)), ("b.jsonl", _mining_game(rotated, 2))]
        result = ml.mine(games, self._losing_fake(), analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual(len(result["puzzles"]), 1)
        self.assertEqual(result["duplicates"], 1)
        with tempfile.TemporaryDirectory() as tmp:
            existing = Path(tmp)
            prefix, bad = rotated[:6], ml.transform_point(5, 5, 5)
            (existing / "known.txt").write_text(
                "name: known\ntype: avoid\nmoves: " + " ".join(f"{r},{c}" for r, c in prefix)
                + f"\nbad: {bad[0]},{bad[1]}\n", encoding="utf-8")
            result = ml.mine(games[:1], self._losing_fake(), existing_dir=existing,
                             analyze_ms=100, verify_ms=900, jobs=1)
            self.assertEqual((result["puzzles"], result["duplicates"]), ([], 1))

    def test_puzzle_files_and_expect_from_runner(self):
        ml = self.ml
        result = ml.mine([("a.jsonl", _mining_game(MINING_MOVES))], self._losing_fake(),
                         analyze_ms=100, verify_ms=900, jobs=1)
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            name = result["puzzles"][0]["name"]
            summary = ml.write_outputs(result, out, lambda directory: {name: False})
            text = (out / "puzzles" / f"{name}.txt").read_text(encoding="utf-8")
            self.assertIn("expect: known-fail\n", text)
            self.assertIn("type: avoid\n", text)
            self.assertIn("moves: " + " ".join(f"{r},{c}" for r, c in MINING_MOVES[:6]) + "\n", text)
            self.assertIn("bad: 5,5\n", text)
            self.assertTrue(text.splitlines()[0].startswith("# mined from "))
            self.assertNotIn("\\", text)
            self.assertIn("| allowed_vct | 1 | 1 |", summary)
            self.assertTrue((out / "candidates.jsonl").read_text(encoding="utf-8").strip())
            ml.write_outputs(result, out, lambda directory: {name: True})
            self.assertIn("expect: pass\n", (out / "puzzles" / f"{name}.txt").read_text(encoding="utf-8"))

    def test_eval_drift_counts_only_and_tolerates_missing_ep(self):
        ml = self.ml
        result = ml.mine([("a.jsonl", _mining_game(MINING_MOVES))], FakeAnalyzer(), analyze_ms=100,
                         verify_ms=900, jobs=1)
        self.assertEqual([c["class"] for c in result["candidates"]], ["eval_drift"])
        self.assertEqual(result["puzzles"], [])
        rows = [{"ply": 4, "ep_loss": None, "classification": "unverified"}]
        cand = ml.find_candidate(rows, MINING_MOVES, 3, "B")
        self.assertEqual((cand["class"], cand["ep_loss"]), ("eval_drift", None))

    def _fake_for(self, games):
        """Fake whose positions after ply 6 are lost for every game, with a bad move at ply 6."""
        ml = self.ml
        losing, dead = {}, []
        for moves in games:
            losing[(ml.position_key(moves[:6]), ml.canonical_move(moves[:6], moves[6]))] = ("vct", 5)
            dead += [ml.position_key(moves[:n]) for n in (8, 10)]
        return FakeAnalyzer(losing, dead=dead)

    def test_opponent_faults_are_informational(self):
        ml = self.ml
        # Ours (black) wins because Rapfi (white) timed out: not our bug.
        theirs = _mining_game(MINING_MOVES[:8], index=7, reason="TIMEOUT", winner="BLACK",
                              extra={"detail": "Rapfi slow"})
        result = ml.mine([("a", theirs)], FakeAnalyzer(), side="Ours", analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual(result["bugs"], [])
        self.assertEqual([f["reason"] for f in result["opponent_faults"]], ["TIMEOUT"])
        # Without --side the loser is unknown to us, so the fault stays a bug signal.
        result = ml.mine([("a", theirs)], FakeAnalyzer(), analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual(len(result["bugs"]), 1)
        with tempfile.TemporaryDirectory() as tmp:
            games = Path(tmp) / "games.jsonl"
            games.write_text(json.dumps(theirs) + "\n", encoding="utf-8")
            argv = [str(games), "--side", "Ours", "--out", str(Path(tmp) / "out"),
                    "--bot", str(Path(tmp) / "missing.exe"), "--existing-puzzles", str(Path(tmp) / "none")]
            with mock.patch.object(ml, "make_engine_analyzer", return_value=FakeAnalyzer()), \
                    contextlib.redirect_stdout(io.StringIO()) as stdout:
                self.assertEqual(ml.main(argv), 0)
            self.assertIn("Opponent faults", stdout.getvalue())

    def test_main_exit_codes(self):
        ml = self.ml
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            lost = base / "lost.jsonl"
            lost.write_text(json.dumps(_mining_game(MINING_MOVES)) + "\n", encoding="utf-8")
            crash = base / "crash.jsonl"  # Ours (black) loses by TIMEOUT
            crash.write_text(json.dumps(_mining_game(MINING_MOVES[:8], reason="TIMEOUT")) + "\n", encoding="utf-8")

            def run(path, analyzer):
                argv = [str(path), "--side", "Ours", "--out", str(base / "out"), "--analyze-ms", "100",
                        "--verify-ms", "900", "--jobs", "1", "--bot", str(base / "missing.exe"),
                        "--existing-puzzles", str(base / "none")]
                with mock.patch.object(ml, "make_engine_analyzer", return_value=analyzer), \
                        contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                    return ml.main(argv)

            self.assertEqual(run(lost, self._losing_fake()), 0)
            self.assertTrue((base / "out" / "summary.md").exists())
            self.assertEqual(run(crash, self._losing_fake()), 1)
            self.assertEqual(run(lost, FakeAnalyzer(fail=ml.AnalyzerError("engine died"))), 1)
            self.assertIn("ANALYZER ERROR", (base / "out" / "summary.md").read_text(encoding="utf-8"))

    def test_analyzer_errors_are_collected_not_raised(self):
        ml = self.ml
        result = ml.mine([("a", _mining_game(MINING_MOVES))], FakeAnalyzer(fail=ml.AnalyzerError("boom")),
                         analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual([e["error"] for e in result["errors"]], ["boom"])
        self.assertEqual((result["candidates"], result["puzzles"]), ([], []))
        # A verification failure is also collected, and the candidate stays unverified.
        real = self._losing_fake()

        def flaky(moves, *, ms, from_ply=0, side=None):
            if ms == 900:
                raise ml.AnalyzerError("deep failed")
            return real(moves, ms=ms, from_ply=from_ply, side=side)

        result = ml.mine([("a", _mining_game(MINING_MOVES))], flaky, analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual([e["error"] for e in result["errors"]], ["deep failed"])
        self.assertEqual((result["candidates"][0]["verified"], result["puzzles"]), (False, []))

    def test_two_bad_moves_at_one_prefix_get_two_files(self):
        ml = self.ml
        other = MINING_MOVES[:6] + [(5, 6)] + MINING_MOVES[7:]
        games = [("a", _mining_game(MINING_MOVES, 1)), ("b", _mining_game(other, 2))]
        result = ml.mine(games, self._fake_for([MINING_MOVES, other]), analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual(len(result["puzzles"]), 2)
        self.assertEqual(result["duplicates"], 0)
        names = {p["name"] for p in result["puzzles"]}
        self.assertEqual(len(names), 2)
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            ml.write_outputs(result, out, None)
            self.assertEqual({p.stem for p in (out / "puzzles").glob("*.txt")}, names)

    def test_step_back_requires_later_ply_still_lost(self):
        ml = self.ml
        dead = [ml.position_key(MINING_MOVES[:n]) for n in (8, 10)]
        shallow = FakeAnalyzer(dead=dead, dead_shallow=[ml.position_key(MINING_MOVES[:6])])
        result = ml.mine([("a", _mining_game(MINING_MOVES))], shallow, analyze_ms=100, verify_ms=900, jobs=1)
        (cand,) = result["candidates"]
        # Lost at the analysis depth only: the deep search finds the later ply holds, so no puzzle.
        self.assertEqual((cand["class"], cand["ply"], cand["verified"], cand["emitted"]),
                         ("lost_before_horizon", 4, False, False))
        self.assertEqual(result["puzzles"], [])

    def test_failed_verification_does_not_hide_a_later_game(self):
        ml = self.ml
        real = self._losing_fake()
        state = {"deep": 0}

        def flaky(moves, *, ms, from_ply=0, side=None):
            rows = real(moves, ms=ms, from_ply=from_ply, side=side)
            if ms == 900:
                state["deep"] += 1
                if state["deep"] <= 2:  # the first game's two deep runs are inconclusive
                    return [{**row, "played_allows_forced_loss": False} for row in rows]
            return rows

        games = [("a", _mining_game(MINING_MOVES, 1)), ("a", _mining_game(MINING_MOVES, 2))]
        result = ml.mine(games, flaky, analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual(len(result["puzzles"]), 1)
        self.assertEqual(result["puzzles"][0]["record"]["game"], 2)
        self.assertEqual(result["duplicates"], 0)

    def test_missed_win_puzzle_and_verification(self):
        ml = self.ml
        key6 = ml.position_key(MINING_MOVES[:6])

        def override(prefix, played, ms):
            if ml.position_key(prefix) != key6:
                return {}
            good = [(4, 4), (4, 5)]
            return {"forced": "win", "forced_len": 3, "best": [4, 4], "score_before": 999990,
                    "top": [{"move": list(m), "score": 999990} for m in good] + [{"move": [3, 3], "score": 10}],
                    "played_missed_forced_win": played not in good}

        result = ml.mine([("a", _mining_game(MINING_MOVES))], FakeAnalyzer(override=override),
                         analyze_ms=100, verify_ms=900, jobs=1)
        (cand,) = result["candidates"]
        self.assertEqual((cand["class"], cand["ply"], cand["emitted"]), ("missed_win", 6, True))
        (puzzle,) = result["puzzles"]
        self.assertEqual((puzzle["kind"], puzzle["extra"]), ("win", {"good": [(4, 4), (4, 5)]}))
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            summary = ml.write_outputs(result, out, None)
            text = (out / "puzzles" / f"{puzzle['name']}.txt").read_text(encoding="utf-8")
            self.assertIn("good: 4,4 4,5\n", text)
            self.assertIn("may be incomplete", text)
            self.assertIn("Win puzzles: 1", summary)
        # Deep runs that do not confirm the missed win verify nothing.
        quiet = FakeAnalyzer(override=lambda p, m, ms: override(p, m, ms) if ms <= 100 else {})
        result = ml.mine([("a", _mining_game(MINING_MOVES))], quiet, analyze_ms=100, verify_ms=900, jobs=1)
        self.assertEqual((result["candidates"][0]["verified"], result["puzzles"]), (False, []))

    def test_forbidden_path(self):
        ml = self.ml
        key6 = ml.position_key(MINING_MOVES[:6])
        fake = FakeAnalyzer(override=lambda prefix, played, ms: (
            {"forbidden": True, "played_allows_forced_loss": True} if ml.position_key(prefix) == key6 else {}))
        result = ml.mine([("a", _mining_game(MINING_MOVES))], fake, analyze_ms=100, verify_ms=900, jobs=1)
        (cand,) = result["candidates"]
        self.assertEqual((cand["class"], cand["ply"], cand["emitted"]), ("forbidden", 6, True))
        self.assertEqual((result["puzzles"][0]["kind"], result["puzzles"][0]["extra"]), ("forbidden", {}))

    def test_max_games_round_robin_across_sources(self):
        ml = self.ml
        games = [(src, _mining_game(MINING_MOVES, i)) for src in ("s0", "s1", "s2") for i in (1, 2, 3)]
        result = ml.mine(games, FakeAnalyzer(), analyze_ms=100, verify_ms=900, max_games=4, jobs=1)
        self.assertEqual(result["lost_games"], 4)
        self.assertEqual([c["source"] for c in result["candidates"]], ["s0", "s1", "s2", "s0"])

    def test_runner_timeout_still_writes_report(self):
        ml = self.ml
        result = ml.mine([("a", _mining_game(MINING_MOVES))], self._losing_fake(),
                         analyze_ms=100, verify_ms=900, jobs=1)

        def slow(directory):
            raise subprocess.TimeoutExpired("test_puzzles", 3600)

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            summary = ml.write_outputs(result, out, slow)
            self.assertIn("puzzle runner failed (TimeoutExpired)", summary)
            self.assertTrue((out / "summary.md").exists())
            self.assertTrue((out / "candidates.jsonl").read_text(encoding="utf-8").strip())
            name = result["puzzles"][0]["name"]
            self.assertIn("expect: known-fail\n", (out / "puzzles" / f"{name}.txt").read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
