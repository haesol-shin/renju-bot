#include <bit>
#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <vector>

#include "omok/board.hpp"
#include "omok/incremental_evaluator.hpp"
#include "omok/move_generator.hpp"
#include "omok/pattern4.hpp"
#include "omok/pattern_evaluator.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/win_checker.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void check(bool condition, const char* expr, int line) {
    if (condition) {
        ++gPassed;
    } else {
        ++gFailed;
        std::cerr << "[FAIL] test_pattern4.cpp:" << line << " -> " << expr << '\n';
    }
}

#define EXPECT(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

using omok::Board;
using omok::Move;
using omok::Stone;
using omok::pattern4::CellGradeLut;
using omok::pattern4::Grade;
using omok::pattern4::LineClass;
using omok::pattern4::LineLut;

void place(Board& board, const std::vector<Move>& blacks, const std::vector<Move>& whites) {
    for (const Move m : blacks) {
        board.makeMove(m, Stone::Black);
    }
    for (const Move m : whites) {
        board.makeMove(m, Stone::White);
    }
}

LineClass classifyAt(const Board& board, Move m, int dir, Stone stone, bool forbid) {
    return LineLut::get(stone, forbid).classify(board.window11(m.r, m.c, dir));
}

Grade gradeBlack(const Board& board, Move m) {
    return omok::pattern4::gradeOfCell(board, m, Stone::Black, true);
}
Grade gradeWhite(const Board& board, Move m) {
    return omok::pattern4::gradeOfCell(board, m, Stone::White, false);
}

// ---------------------------------------------------------------------------
// 1. Directional classes: dead three, live three, broken three, edge cases.
// ---------------------------------------------------------------------------
void testLineClasses() {
    {  // O . _ B B . O  -> filling the gap makes the dead three `O.BBB.O` (only one free 5-window).
        Board board;
        place(board, {{7, 5}, {7, 6}}, {{7, 3}, {7, 9}});
        EXPECT(classifyAt(board, {7, 7}, 0, Stone::Black, true) == LineClass::Block3);
        EXPECT(classifyAt(board, {7, 4}, 0, Stone::Black, true) == LineClass::Block3);
    }
    {  // . . _ B B . . -> genuine open three.
        Board board;
        place(board, {{7, 5}, {7, 6}}, {{0, 0}});
        EXPECT(classifyAt(board, {7, 7}, 0, Stone::Black, true) == LineClass::Flex3);
        EXPECT(classifyAt(board, {7, 4}, 0, Stone::Black, true) == LineClass::Flex3);
    }
    {  // Broken three B . B B (open on both sides) is a real three too.
        Board board;
        place(board, {{7, 5}, {7, 7}}, {{0, 0}});
        EXPECT(classifyAt(board, {7, 6}, 0, Stone::Black, true) == LineClass::Flex3);
        EXPECT(classifyAt(board, {7, 8}, 0, Stone::Black, true) == LineClass::Flex3Gap);
    }
    {  // Wall-adjacent three: |B B _ . . O has no room for an open four.
        Board board;
        place(board, {{7, 0}, {7, 1}}, {{7, 6}});
        EXPECT(classifyAt(board, {7, 2}, 0, Stone::Black, true) == LineClass::Block3);
    }
    {  // Fours: closed four, open four, five, split four.
        Board board;
        place(board, {{7, 4}, {7, 5}, {7, 6}}, {{7, 3}});
        EXPECT(classifyAt(board, {7, 7}, 0, Stone::Black, true) == LineClass::Block4);
        Board open;
        place(open, {{7, 4}, {7, 5}, {7, 6}}, {{0, 0}});
        EXPECT(classifyAt(open, {7, 7}, 0, Stone::Black, true) == LineClass::Flex4);
        Board five;
        place(five, {{7, 4}, {7, 5}, {7, 6}, {7, 7}}, {{0, 0}});
        EXPECT(classifyAt(five, {7, 8}, 0, Stone::Black, true) == LineClass::Five);
        Board split;
        place(split, {{7, 4}, {7, 5}, {7, 7}}, {{7, 3}, {7, 9}});
        EXPECT(classifyAt(split, {7, 6}, 0, Stone::Black, true) == LineClass::Block4);
    }
    {  // Overline: black forbidden, white fine.
        Board board;
        place(board, {{7, 3}, {7, 4}, {7, 5}, {7, 7}, {7, 8}}, {});
        EXPECT(classifyAt(board, {7, 6}, 0, Stone::Black, true) == LineClass::Overline);
        Board wb;
        place(wb, {{0, 0}}, {{7, 3}, {7, 4}, {7, 5}, {7, 7}, {7, 8}});
        EXPECT(classifyAt(wb, {7, 6}, 0, Stone::White, false) == LineClass::Five);
    }
    {  // Overline-protected three: black B B B . B? placing next to X.XXX is NOT a flex three.
        Board board;
        place(board, {{7, 2}, {7, 5}, {7, 6}}, {});
        // Filling (7,7) gives `B..BBB`: the open-four cell (7,4) would make 4-7? check class != Flex3
        // only if the extension is overline; here cell (7,7): stones 5,6,7 + black at 2.
        // Four 4-7 (placing (7,4)) has five points (7,3) [run 2..7 = 6 -> overline] and (7,8):
        // one valid five point, but four 5-8 has (7,4) and (7,9) -> true open three.
        EXPECT(classifyAt(board, {7, 7}, 0, Stone::Black, true) == LineClass::Flex3);
    }
}

// ---------------------------------------------------------------------------
// 2. Cell grades: black 4-4 / 3-3 / overline, white 3-3 / 4-4 / overline, checker agreement.
// ---------------------------------------------------------------------------
void testCellGrades() {
    omok::RenjuRuleChecker renju{};
    {  // 4-4 cell at (7,7).
        Board board;
        place(board, {{7, 4}, {7, 5}, {7, 6}, {4, 7}, {5, 7}, {6, 7}}, {{7, 3}, {3, 7}});
        EXPECT(gradeBlack(board, {7, 7}) == Grade::Forbidden);
        EXPECT(renju.checkForbidden(board, {7, 7}, Stone::Black) == omok::ForbiddenType::DoubleFour);
        EXPECT(CellGradeLut::get(false).entry(omok::pattern4::packCell(
                                                  board, 7, 7, LineLut::get(Stone::Black, false))) !=
               0U);

        Board wb;  // same shape for white (ends blocked) = double four, legal and winning.
        place(wb, {{7, 3}, {3, 7}}, {{7, 4}, {7, 5}, {7, 6}, {4, 7}, {5, 7}, {6, 7}});
        EXPECT(gradeWhite(wb, {7, 7}) == Grade::FourFour);
    }
    {  // 3-3 cell at (7,7): flagged, and the checker agrees it is forbidden.
        Board board;
        place(board, {{7, 5}, {7, 6}, {5, 7}, {6, 7}}, {{0, 0}});
        EXPECT(gradeBlack(board, {7, 7}) == Grade::ThreeThree);
        const auto entry = CellGradeLut::get(true).entry(
            omok::pattern4::packCell(board, 7, 7, LineLut::get(Stone::Black, true)));
        EXPECT(CellGradeLut::maybeDoubleThree(entry));
        EXPECT(renju.checkForbidden(board, {7, 7}, Stone::Black) == omok::ForbiddenType::DoubleThree);

        Board wb;
        place(wb, {{0, 0}}, {{7, 5}, {7, 6}, {5, 7}, {6, 7}});
        EXPECT(gradeWhite(wb, {7, 7}) == Grade::ThreeThree);
    }
    {  // 4-3 cell is legal for black.
        Board board;
        place(board, {{7, 4}, {7, 5}, {7, 6}, {5, 7}, {6, 7}}, {{7, 3}, {0, 0}});
        EXPECT(gradeBlack(board, {7, 7}) == Grade::FourThree);
        EXPECT(!renju.isForbidden(board, {7, 7}, Stone::Black));
    }
    {  // Overline cell: black Forbidden, white Five.
        Board board;
        place(board, {{7, 3}, {7, 4}, {7, 5}, {7, 7}, {7, 8}}, {{0, 0}});
        EXPECT(gradeBlack(board, {7, 6}) == Grade::Forbidden);
        EXPECT(renju.checkForbidden(board, {7, 6}, Stone::Black) == omok::ForbiddenType::Overline);
        Board wb;
        place(wb, {{0, 0}}, {{7, 3}, {7, 4}, {7, 5}, {7, 7}, {7, 8}});
        EXPECT(gradeWhite(wb, {7, 6}) == Grade::Five);
    }
    {  // Exact five beats an overline on another line (legal winning move).
        Board board;
        place(board, {{7, 3}, {7, 4}, {7, 5}, {7, 6}, {3, 7}, {4, 7}, {5, 7}, {6, 7}, {9, 9}}, {{0, 0}});
        // (7,7): row run 3..7 = five; column run 3..7 = five -> Five.
        EXPECT(gradeBlack(board, {7, 7}) == Grade::Five);
    }
}

// ---------------------------------------------------------------------------
// 3. False three: a Black "three" whose open-four cells are all forbidden is not an open three.
// ---------------------------------------------------------------------------
void testFalseThree() {
    omok::RenjuRuleChecker renju{};
    omok::IncrementalPatternEvaluator ev{};
    {  // Live three on row 7, with both open-four cells (7,4) and (7,8) forbidden (4-4).
        Board board;
        place(board,
              {{7, 5}, {7, 6}, {7, 7}, {8, 4}, {9, 4}, {10, 4}, {8, 8}, {9, 8}, {10, 8}},
              {{11, 4}, {11, 8}, {0, 0}, {0, 14}});
        EXPECT(renju.checkForbidden(board, {7, 4}, Stone::Black) == omok::ForbiddenType::DoubleFour);
        EXPECT(renju.checkForbidden(board, {7, 8}, Stone::Black) == omok::ForbiddenType::DoubleFour);
        ev.reset(board);
        EXPECT(ev.blackCounts().openThree >= 1);  // the raw line scan still sees a three
        if constexpr (omok::pattern4::kEnableCellTable) {
            EXPECT(ev.cellGrade(Stone::Black, {7, 4}) == Grade::Forbidden);
            EXPECT(ev.cellGrade(Stone::Black, {7, 8}) == Grade::Forbidden);
        }
        if constexpr (omok::pattern4::kEnableCellTable && omok::pattern4::kEnableEffectiveThree) {
            const omok::TacticalSummary ts = ev.tacticalSummary(Stone::White);
            EXPECT(ts.oppOpenThree == 0);  // false three: not counted as open
            EXPECT(ev.tacticalSummary(Stone::Black).ownOpenThree == 0);
        }
    }
    if constexpr (omok::pattern4::kEnableCellTable && omok::pattern4::kEnableEffectiveThree) {
        // The static evaluation must not reward a false three like a real one: the only
        // difference between the boards is the stone (10,4) that makes (7,4) a 4-4 point.
        Board falseThree;
        place(falseThree,
              {{7, 5}, {7, 6}, {7, 7}, {8, 4}, {9, 4}, {10, 4}, {8, 8}, {9, 8}, {10, 8}},
              {{11, 4}, {11, 8}, {0, 0}, {0, 14}});
        Board realThree;
        place(realThree, {{7, 5}, {7, 6}, {7, 7}, {8, 4}, {9, 4}, {8, 8}, {9, 8}, {10, 8}},
              {{11, 4}, {11, 8}, {0, 0}, {0, 14}});
        ev.reset(falseThree);
        const int falseEval = ev.evaluateCurrent(Stone::Black);
        ev.reset(realThree);
        EXPECT(ev.tacticalSummary(Stone::Black).ownOpenThree >= 1);
        EXPECT(ev.evaluateCurrent(Stone::Black) - falseEval >= 25000);
    }
    {  // Control: the same three without the vertical fours is a real open three.
        Board board;
        place(board, {{7, 5}, {7, 6}, {7, 7}}, {{0, 0}});
        ev.reset(board);
        if constexpr (omok::pattern4::kEnableCellTable) {
            EXPECT(ev.cellGrade(Stone::Black, {7, 4}) == Grade::Flex4);
        }
        EXPECT(ev.tacticalSummary(Stone::Black).ownOpenThree == 1);
        EXPECT(ev.tacticalSummary(Stone::White).oppOpenThree == 1);
    }
    {  // Dead three `O.BBB.O` is a closed three, never an open three.
        Board board;
        place(board, {{7, 5}, {7, 6}, {7, 7}}, {{7, 3}, {7, 9}});
        ev.reset(board);
        EXPECT(ev.tacticalSummary(Stone::Black).ownOpenThree == 0);
        EXPECT(ev.tacticalSummary(Stone::Black).ownClosedThree >= 1);
    }
}

// ---------------------------------------------------------------------------
// 4. Generator: dead three is not an open-three move, forbidden cells are dropped, defence
//    priority on opponent combo cells.
// ---------------------------------------------------------------------------
void testGenerator() {
    omok::WinChecker win{};
    omok::RenjuRuleChecker renju{};
    omok::CandidateMoveGenerator gen(win, renju);
    std::array<omok::ScoredMove, omok::kBoardCells> buf{};

    {  // Dead three formed by (7,7): `O . B B _ . O`.
        Board board;
        place(board, {{7, 5}, {7, 6}}, {{7, 3}, {7, 9}});
        if constexpr (omok::pattern4::kEnableCellGenerator) {
            EXPECT(gen.heuristicMoveScore(board, {7, 7}, Stone::Black) < 2200);
        }
        // Live counterpart scores as an open-three move.
        Board live;
        place(live, {{7, 5}, {7, 6}}, {{0, 0}, {14, 14}});
        EXPECT(gen.heuristicMoveScore(live, {7, 7}, Stone::Black) >= 2200);
    }
    {  // Black 4-4 cell is not offered to Black (either mode); White sees no defence value there.
        Board board;
        place(board, {{7, 4}, {7, 5}, {7, 6}, {4, 7}, {5, 7}, {6, 7}}, {{7, 3}, {3, 7}, {0, 0}});
        EXPECT(renju.isForbidden(board, {7, 7}, Stone::Black));
        for (const bool lazy : {false, true}) {
            int count = 0;
            gen.generateForSearch(board, Stone::Black, buf, count, lazy);
            bool offered = false;
            for (int i = 0; i < count; ++i) {
                offered = offered || (buf[static_cast<std::size_t>(i)].move == Move{7, 7});
            }
            if (!lazy || omok::pattern4::kSkipForbiddenInLazyMode) {
                EXPECT(!offered);
            }
        }
        if constexpr (omok::pattern4::kEnableCellGenerator && omok::pattern4::kEnableDefenseComboBonus) {
            EXPECT(gen.heuristicMoveScore(board, {7, 7}, Stone::White) < 2200);
        }
    }
    {  // White double four cell is an open-four-tier move for White.
        Board board;
        place(board, {{0, 0}}, {{7, 4}, {7, 5}, {7, 6}, {4, 7}, {5, 7}, {6, 7}});
        EXPECT(gen.heuristicMoveScore(board, {7, 7}, Stone::White) >= 16200);
    }
    if constexpr (omok::pattern4::kEnableCellGenerator && omok::pattern4::kEnableDefenseComboBonus) {
        // Defence priority: Black 4-3 cell is White's top candidate.
        Board board;
        place(board, {{7, 4}, {7, 5}, {7, 6}, {5, 7}, {6, 7}}, {{7, 3}, {0, 0}});
        EXPECT(gradeBlack(board, {7, 7}) == Grade::FourThree);
        int count = 0;
        gen.generateForSearch(board, Stone::White, buf, count, true);
        int bestIdx = 0;
        for (int i = 1; i < count; ++i) {
            if (buf[static_cast<std::size_t>(i)].score > buf[static_cast<std::size_t>(bestIdx)].score) {
                bestIdx = i;
            }
        }
        EXPECT(count > 0 && buf[static_cast<std::size_t>(bestIdx)].move == Move{7, 7});
    }
    {  // White overline cell wins immediately.
        Board board;
        place(board, {{0, 0}}, {{7, 3}, {7, 4}, {7, 5}, {7, 7}, {7, 8}});
        int count = 0;
        const omok::TacticalStatus st = gen.generateForSearch(board, Stone::White, buf, count, true);
        EXPECT(st == omok::TacticalStatus::ImmediateWin && count == 1 && buf[0].move == Move{7, 6});
    }
}

// ---------------------------------------------------------------------------
// 5. Independent oracle: LUT grades vs WinChecker / RenjuRuleChecker on random positions.
// ---------------------------------------------------------------------------
int countWinCells(const Board& board, Stone s, const omok::WinChecker& win) {
    int n = 0;
    for (int r = 0; r < Board::kSize; ++r) {
        for (int c = 0; c < Board::kSize; ++c) {
            if (board.isEmpty(r, c) && win.wouldWin(board, {r, c}, s)) {
                ++n;
            }
        }
    }
    return n;
}

// Five points on x's line (bit mask over offsets -5..+5) once `stone` stands on both x and y:
// empty cells z whose filling yields a five-run (exactly 5 for black, >= 5 for white) containing x.
unsigned fivePointMask(const Board& board, Move x, Move y, Stone stone, int dr, int dc) {
    auto cell = [&](Move p) {
        return (p == x || p == y) ? stone : board.at(p);
    };
    unsigned mask = 0;
    for (int j = -5; j <= 5; ++j) {
        const Move z{x.r + j * dr, x.c + j * dc};
        if (z == x || z == y || !board.isEmpty(z)) {
            continue;
        }
        int lo = 0;
        while (Board::isInBounds(z.r + (lo - 1) * dr, z.c + (lo - 1) * dc) &&
               cell(Move{z.r + (lo - 1) * dr, z.c + (lo - 1) * dc}) == stone) {
            --lo;
        }
        int hi = 0;
        while (Board::isInBounds(z.r + (hi + 1) * dr, z.c + (hi + 1) * dc) &&
               cell(Move{z.r + (hi + 1) * dr, z.c + (hi + 1) * dc}) == stone) {
            ++hi;
        }
        const int len = hi - lo + 1;
        const int xOff = -j;  // x relative to z along the line
        const bool five = (stone == Stone::Black) ? (len == 5) : (len >= 5);
        if (five && xOff >= lo && xOff <= hi) {
            mask |= 1U << static_cast<unsigned>(j + 5);
        }
    }
    return mask;
}

// True if some empty y on one of x's lines (|offset| <= 4) turns `stone` on x into an open four
// (black: two five points five apart; white: any two five points) on that line.
bool hasOpenFourExtension(const Board& board, Move x, Stone stone) {
    for (const auto& [dr, dc] : omok::kDirections) {
        for (int k = -4; k <= 4; ++k) {
            if (k == 0) {
                continue;
            }
            const Move y{x.r + k * dr, x.c + k * dc};
            if (!board.isEmpty(y)) {
                continue;
            }
            const unsigned created = fivePointMask(board, x, y, stone, dr, dc);
            const int n = std::popcount(created);
            const bool openFour =
                (stone == Stone::Black)
                    ? (n == 2 && (std::bit_width(created) - 1 - std::countr_zero(created)) == 5)
                    : (n >= 2);
            if (openFour) {
                return true;
            }
        }
    }
    return false;
}

void testOracleAgreement() {
    omok::WinChecker win{};
    omok::RenjuRuleChecker renju{};
    std::mt19937 rng(20270101U);

    long cellsChecked = 0;
    long fourCells = 0;
    long flex3Cells = 0;
    long forbiddenCells = 0;
    int mismatches = 0;
    int forbidMismatch = 0;
    int threeMismatch = 0;

    for (int game = 0; game < 260; ++game) {
        Board board;
        const int stones = 12 + static_cast<int>(rng() % 40U);
        Stone side = Stone::Black;
        for (int i = 0; i < stones; ++i) {
            // Cluster stones around the centre so lines actually form.
            Move m{};
            for (int tries = 0; tries < 50; ++tries) {
                m = Move{5 + static_cast<int>(rng() % 6U), 5 + static_cast<int>(rng() % 6U)};
                if (board.isEmpty(m)) {
                    break;
                }
            }
            if (!board.isEmpty(m)) {
                continue;
            }
            board.makeMove(m, side);
            side = omok::opposite(side);
        }

        for (const Stone colour : {Stone::Black, Stone::White}) {
            const bool forbidden = (colour == Stone::Black);
            const int preWins = countWinCells(board, colour, win);
            for (int r = 4; r < 11; ++r) {
                for (int c = 4; c < 11; ++c) {
                    const Move x{r, c};
                    if (!board.isEmpty(x)) {
                        continue;
                    }
                    ++cellsChecked;
                    const LineLut& lut = LineLut::get(colour, forbidden);
                    const std::uint8_t entry =
                        CellGradeLut::get(forbidden).entry(omok::pattern4::packCell(board, r, c, lut));
                    const Grade g = CellGradeLut::gradeOf(entry);

                    // Five <=> wouldWin.
                    const bool wins = win.wouldWin(board, x, colour);
                    if ((g == Grade::Five) != wins) {
                        ++mismatches;
                    }

                    if (forbidden) {
                        const omok::ForbiddenType ft = renju.checkForbidden(board, x, colour);
                        const bool lineForbidden =
                            (ft == omok::ForbiddenType::Overline || ft == omok::ForbiddenType::DoubleFour);
                        ++forbiddenCells;
                        if (!wins && lineForbidden != (g == Grade::Forbidden)) {
                            ++forbidMismatch;
                        }
                        // LUT says "no 3-3 risk and not forbidden" => the checker must agree it is legal.
                        if (!wins && g != Grade::Forbidden && !CellGradeLut::maybeDoubleThree(entry) &&
                            ft != omok::ForbiddenType::None) {
                            ++forbidMismatch;
                        }
                        // Checker 3-3 => the LUT flagged the cell.
                        if (!wins && ft == omok::ForbiddenType::DoubleThree &&
                            !CellGradeLut::maybeDoubleThree(entry)) {
                            ++forbidMismatch;
                        }
                        if (g == Grade::Forbidden || wins) {
                            continue;
                        }
                    }
                    if (wins) {
                        continue;
                    }

                    // Four structure: only on positions without any pre-existing win cell.
                    if (preWins == 0) {
                        const bool open3 = hasOpenFourExtension(board, x, colour);
                        board.makeMove(x, colour);
                        const int after = countWinCells(board, colour, win);
                        board.unmakeMove();

                        const bool fourGrade = (g == Grade::Block4 || g == Grade::FourThree);
                        const bool doubleGrade = (g == Grade::Flex4 || g == Grade::FourFour);
                        if (fourGrade && after != 1) {
                            ++mismatches;
                        }
                        if (doubleGrade && after < 2) {
                            ++mismatches;
                        }
                        if ((g == Grade::None || g == Grade::Flex3 || g == Grade::ThreeThree) && after != 0) {
                            ++mismatches;
                        }
                        fourCells += (after > 0) ? 1 : 0;

                        // Open-three structure through x <=> some line class is Flex3.
                        bool dirFlex3 = false;
                        for (int d = 0; d < 4; ++d) {
                            const LineClass lc = lut.classify(board.window11(r, c, d));
                            dirFlex3 = dirFlex3 || lc == LineClass::Flex3 || lc == LineClass::Flex3Gap;
                        }
                        if (after == 0 && dirFlex3 != open3) {
                            ++threeMismatch;
                        }
                        flex3Cells += dirFlex3 ? 1 : 0;
                    }
                }
            }
        }
    }

    EXPECT(cellsChecked > 8000);
    EXPECT(fourCells > 200);
    EXPECT(flex3Cells > 200);
    EXPECT(forbiddenCells > 5000);
    EXPECT(mismatches == 0);
    EXPECT(forbidMismatch == 0);
    EXPECT(threeMismatch == 0);
    std::cerr << "[info] oracle: cells=" << cellsChecked << " fourCells=" << fourCells
              << " flex3Cells=" << flex3Cells << " mismatches=" << mismatches
              << " forbidMismatch=" << forbidMismatch << " threeMismatch=" << threeMismatch << '\n';
}

// ---------------------------------------------------------------------------
// 6. Incremental per-cell tables == full recomputation (random make / unmake fuzz).
// ---------------------------------------------------------------------------
void testIncrementalCellTables() {
    const omok::RuleConfig cfg{};
    omok::IncrementalPatternEvaluator inc(cfg);
    omok::IncrementalPatternEvaluator fresh(cfg);
    omok::PatternEvaluator full(cfg);
    std::mt19937 rng(20270102U);

    long checks = 0;
    int cellMismatch = 0;
    int countMismatch = 0;
    int evalMismatch = 0;
    int nonTrivial = 0;

    for (int game = 0; game < 90; ++game) {
        Board board;
        inc.reset(board);
        Stone side = Stone::Black;
        const int steps = 70 + static_cast<int>(rng() % 120U);
        for (int step = 0; step < steps; ++step) {
            const bool unmake = board.moveCount() > 0 && ((rng() % 4U) == 0U || board.moveCount() >= 80);
            if (unmake) {
                const omok::MoveRecord last = board.history().back();
                board.unmakeMove();
                inc.onUnmakeMove(board, last.move, last.stone);
                side = last.stone;
            } else {
                Move m{};
                for (int tries = 0; tries < 64; ++tries) {
                    const bool nearCentre = (rng() % 4U) != 0U;
                    m = nearCentre ? Move{4 + static_cast<int>(rng() % 7U), 4 + static_cast<int>(rng() % 7U)}
                                   : Move{static_cast<int>(rng() % 15U), static_cast<int>(rng() % 15U)};
                    if (board.isEmpty(m)) {
                        break;
                    }
                }
                if (!board.isEmpty(m)) {
                    continue;
                }
                board.makeMove(m, side);
                inc.onMakeMove(board, m, side);
                side = omok::opposite(side);
            }

            ++checks;
            omok::pattern4::CellCounts refBlack{};
            omok::pattern4::CellCounts refWhite{};
            omok::pattern4::countCells(board, true, false, refBlack, refWhite);
            if constexpr (omok::pattern4::kEnableCellTable) {
                if (!(inc.cellCounts(Stone::Black) == refBlack) ||
                    !(inc.cellCounts(Stone::White) == refWhite)) {
                    ++countMismatch;
                }
                for (int r = 0; r < Board::kSize; ++r) {
                    for (int c = 0; c < Board::kSize; ++c) {
                        const Move m{r, c};
                        if (inc.cellGrade(Stone::Black, m) != gradeBlack(board, m) ||
                            inc.cellGrade(Stone::White, m) != gradeWhite(board, m)) {
                            ++cellMismatch;
                        }
                    }
                }
            }
            nonTrivial += (refBlack.count(Grade::Flex3) + refWhite.count(Grade::Flex3) +
                           refBlack.count(Grade::Block4) + refWhite.count(Grade::Block4)) > 0
                              ? 1
                              : 0;

            fresh.reset(board);
            if (inc.evaluateCurrent(Stone::Black) != fresh.evaluateCurrent(Stone::Black) ||
                inc.evaluateCurrent(Stone::White) != fresh.evaluateCurrent(Stone::White) ||
                inc.evaluateCurrent(Stone::Black) != full.evaluate(board, Stone::Black) ||
                inc.evaluateCurrent(Stone::White) != full.evaluate(board, Stone::White)) {
                ++evalMismatch;
            }
        }
        while (board.moveCount() > 0) {
            const omok::MoveRecord last = board.history().back();
            board.unmakeMove();
            inc.onUnmakeMove(board, last.move, last.stone);
        }
        if constexpr (omok::pattern4::kEnableCellTable) {
            EXPECT(inc.cellCounts(Stone::Black) == omok::pattern4::CellCounts{});
            EXPECT(inc.cellCounts(Stone::White) == omok::pattern4::CellCounts{});
        }
    }

    EXPECT(checks > 5000);
    EXPECT(nonTrivial > 1000);
    EXPECT(cellMismatch == 0);
    EXPECT(countMismatch == 0);
    EXPECT(evalMismatch == 0);
    std::cerr << "[info] incremental cells: checks=" << checks << " nonTrivial=" << nonTrivial
              << " cellMismatch=" << cellMismatch << " countMismatch=" << countMismatch
              << " evalMismatch=" << evalMismatch << '\n';
}

// ---------------------------------------------------------------------------
// 7. Exhaustive: the cheap prefilter never hides a threat (all 3^10 neighbourhoods, 4 LUTs).
// ---------------------------------------------------------------------------
void testPrefilterExhaustive() {
    int hidden = 0;
    int ordering = 0;
    long threats = 0;
    for (const Stone stone : {Stone::Black, Stone::White}) {
        for (const bool forbid : {false, true}) {
            const LineLut& lut = LineLut::get(stone, forbid);
            const std::uint64_t own = (stone == Stone::Black) ? 1ULL : 2ULL;
            for (unsigned state = 0; state < 59049U; ++state) {
                std::uint64_t w = 0;
                unsigned s = state;
                for (int off = -5; off <= 5; ++off) {
                    if (off == 0) {
                        continue;
                    }
                    const unsigned digit = s % 3U;
                    s /= 3U;
                    const std::uint64_t code = (digit == 0U) ? 0ULL : (digit == 1U ? own : 3ULL);
                    w |= code << (static_cast<unsigned>(off + 5) * 2U);
                }
                const LineClass lc = lut.classifyKnown(w);
                const bool threat = static_cast<int>(lc) >= static_cast<int>(LineClass::Flex3Gap);
                threats += threat ? 1 : 0;
                if (threat && !lut.mayThreaten(w)) {
                    ++hidden;
                }
                // The cheap own-stone test of classify() must agree with the full classifier.
                if (lut.classify(w) != lc) {
                    ++ordering;
                }
            }
        }
    }
    EXPECT(threats > 10000);
    EXPECT(hidden == 0);
    EXPECT(ordering == 0);
}

}  // namespace

int main() {
    testPrefilterExhaustive();
    testLineClasses();
    testCellGrades();
    testFalseThree();
    testGenerator();
    testOracleAgreement();
    testIncrementalCellTables();

    std::cout << "test_pattern4: passed=" << gPassed << " failed=" << gFailed << '\n';
    return gFailed == 0 ? 0 : 1;
}
