#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "omok/board.hpp"
#include "omok/cli_options.hpp"
#include "omok/incremental_evaluator.hpp"
#include "omok/move_generator.hpp"
#include "omok/opening_book.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/strategy_factory.hpp"
#include "omok/vcf_search.hpp"
#include "omok/vcf_strategy.hpp"
#include "omok/win_checker.hpp"

namespace omok {

struct OpenThreeSearchTestAccess {
    static int replies(const VcfSearchStrategy& search, Board& board, Stone side,
                       std::array<ScoredMove, kBoardCells>& moves) {
        int count = 0;
        search.moveGenerator_.generateForSearch(board, side, moves, count, true);
        return search.restrictOpenThreeReplies(board, side, moves, count, TimePoint::max());
    }

    static bool searchesEmptyReplyAsMate(const VcfSearchStrategy& search) {
        using Mode = VcfSearchStrategy::OpenThreeMode;
        return search.kOpenThreeMode != Mode::Off && search.kOpenThreeMode != Mode::Restrict;
    }

    static int score(VcfSearchStrategy& search, const Board& board, Stone side) {
        auto& worker = search.mainWorker_;
        worker.board = board;
        worker.evaluator->reset(board);
        worker.hardDeadline = TimePoint::max();
        worker.enableVcf = false;
        return search.negamax(worker, side, 1, -2000000, 2000000, 1, 0);
    }
};

}  // namespace omok

namespace {

int gPassed = 0;
int gFailed = 0;

void check(bool condition, const char* expr, int line) {
    if (condition) {
        ++gPassed;
    } else {
        ++gFailed;
        std::cerr << "[FAIL] test_exp009.cpp:" << line << " -> " << expr << '\n';
    }
}

#define EXPECT(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

using omok::Board;
using omok::Move;
using omok::Stone;

void place(Board& board, const std::vector<Move>& blacks, const std::vector<Move>& whites) {
    for (const Move m : blacks) {
        board.makeMove(m, Stone::Black);
    }
    for (const Move m : whites) {
        board.makeMove(m, Stone::White);
    }
}

bool sameSummary(const omok::TacticalSummary& a, const omok::TacticalSummary& b) {
    return a.ownFive == b.ownFive && a.oppFive == b.oppFive && a.ownFour == b.ownFour &&
           a.oppFour == b.oppFour && a.ownOpenThree == b.ownOpenThree &&
           a.oppOpenThree == b.oppOpenThree && a.ownClosedThree == b.ownClosedThree &&
           a.oppClosedThree == b.oppClosedThree;
}

// ---------------------------------------------------------------------------
// 1. TacticalSummary basics.
// ---------------------------------------------------------------------------
void testTacticalSummaryBasics() {
    omok::IncrementalPatternEvaluator ev{};

    {  // Empty board.
        Board board;
        ev.reset(board);
        const omok::TacticalSummary ts = ev.tacticalSummary(Stone::Black);
        EXPECT(ts.ownFive == 0 && ts.oppFive == 0 && ts.ownFour == 0 && ts.oppFour == 0);
        EXPECT(ts.ownOpenThree == 0 && ts.oppOpenThree == 0);
    }

    {  // Black closed four (white blocks one end) + white open three.
        Board board;
        place(board, {{7, 3}, {7, 4}, {7, 5}, {7, 6}}, {{7, 2}, {10, 5}, {10, 6}, {10, 7}});
        ev.reset(board);
        const omok::TacticalSummary b = ev.tacticalSummary(Stone::Black);
        const omok::TacticalSummary w = ev.tacticalSummary(Stone::White);
        EXPECT(b.ownFour == 1 && b.oppFour == 0);
        EXPECT(w.oppFour == 1 && w.ownFour == 0);  // perspective swap
        EXPECT(w.ownOpenThree == 1 && b.oppOpenThree == 1);
        EXPECT(b.ownFive == 0 && w.ownFive == 0);
    }

    {  // White five on board.
        Board board;
        place(board, {{0, 0}, {0, 2}, {0, 4}, {0, 6}}, {{5, 5}, {5, 6}, {5, 7}, {5, 8}, {5, 9}});
        ev.reset(board);
        EXPECT(ev.tacticalSummary(Stone::White).ownFive == 1);
        EXPECT(ev.tacticalSummary(Stone::Black).oppFive == 1);
    }

    {  // Split four B B . B B counts as a four.
        Board board;
        place(board, {{4, 4}, {4, 5}, {4, 7}, {4, 8}}, {{9, 1}, {9, 3}, {12, 12}, {1, 12}});
        ev.reset(board);
        EXPECT(ev.tacticalSummary(Stone::Black).ownFour >= 1);
    }

    {  // Overlapping 1-gap pairs: B W . W W . W . must count the open three (W W . W),
       // not lose it to the preceding blocked closed three (B W . W W).
        Board board;
        place(board, {{7, 1}, {0, 0}, {0, 2}, {0, 4}}, {{7, 2}, {7, 4}, {7, 5}, {7, 7}});
        ev.reset(board);
        EXPECT(ev.tacticalSummary(Stone::White).ownOpenThree >= 1);
        EXPECT(ev.tacticalSummary(Stone::Black).oppOpenThree >= 1);
    }
}

// ---------------------------------------------------------------------------
// 2. Randomised equivalence: a non-Normal TacticalStatus implies a non-zero four/five count,
//    and the incremental summary (with the pattern cache) matches a fresh reset.
// ---------------------------------------------------------------------------
void testSummaryGeneratorEquivalence() {
    omok::WinChecker winChecker{};
    omok::RenjuRuleChecker renju{};
    omok::CandidateMoveGenerator gen(winChecker, renju);
    omok::IncrementalPatternEvaluator inc{};
    omok::IncrementalPatternEvaluator fresh{};

    std::mt19937 rng(20261130U);
    std::array<omok::ScoredMove, omok::kBoardCells> buf{};

    long positions = 0;
    long fourPositions = 0;
    long nonNormalPositions = 0;
    int equivViolations = 0;
    int incrementalMismatch = 0;

    for (int game = 0; game < 700; ++game) {
        Board board;
        inc.reset(board);
        Stone turn = Stone::Black;
        std::vector<Move> played;
        const int maxPlies = 40 + static_cast<int>(rng() % 50U);

        board.makeMove({7, 7}, turn);
        inc.onMakeMove(board, {7, 7}, turn);
        played.push_back({7, 7});
        turn = omok::opposite(turn);

        for (int ply = 1; ply < maxPlies; ++ply) {
            // Candidate cells: empty within radius 1 (80%) or 2 (20%) of any stone.
            std::vector<Move> cands;
            const int radius = (rng() % 5U == 0U) ? 2 : 1;
            for (int r = 0; r < omok::kBoardSize; ++r) {
                for (int c = 0; c < omok::kBoardSize; ++c) {
                    if (!board.isEmpty(r, c)) {
                        continue;
                    }
                    bool near = false;
                    for (int dr = -radius; dr <= radius && !near; ++dr) {
                        for (int dc = -radius; dc <= radius; ++dc) {
                            if (board.at(r + dr, c + dc) != Stone::Empty) {
                                near = true;
                                break;
                            }
                        }
                    }
                    if (near) {
                        cands.push_back({r, c});
                    }
                }
            }
            if (cands.empty()) {
                break;
            }

            // Equivalence check for the side to move.
            ++positions;
            const omok::TacticalSummary ts = inc.tacticalSummary(turn);
            const bool anyFour =
                (ts.ownFive + ts.oppFive + ts.ownFour + ts.oppFour) > 0;
            fourPositions += anyFour ? 1 : 0;
            for (const bool lazy : {false, true}) {
                int count = 0;
                const omok::TacticalStatus status = gen.generateForSearch(board, turn, buf, count, lazy);
                if (status != omok::TacticalStatus::Normal) {
                    ++nonNormalPositions;
                    if (!anyFour) {
                        ++equivViolations;
                    }
                }
            }

            // Incremental vs fresh summary for both perspectives.
            fresh.reset(board);
            if (!sameSummary(inc.tacticalSummary(Stone::Black), fresh.tacticalSummary(Stone::Black)) ||
                !sameSummary(inc.tacticalSummary(Stone::White), fresh.tacticalSummary(Stone::White)) ||
                inc.evaluateCurrent(turn) != fresh.evaluateCurrent(turn)) {
                ++incrementalMismatch;
            }

            // Play a random legal move.
            Move chosen = omok::kInvalidMove;
            for (int attempt = 0; attempt < 12; ++attempt) {
                const Move m = cands[rng() % cands.size()];
                if (!renju.isForbidden(board, m, turn)) {
                    chosen = m;
                    break;
                }
            }
            if (!chosen.isValid()) {
                break;
            }
            board.makeMove(chosen, turn);
            inc.onMakeMove(board, chosen, turn);
            played.push_back(chosen);
            if (winChecker.checkWin(board, chosen, turn)) {
                break;
            }
            turn = omok::opposite(turn);
        }

        // Unwind and verify the evaluator returns to the empty-board summary.
        for (std::size_t i = played.size(); i > 0; --i) {
            const Move m = played[i - 1];
            const Stone s = board.at(m);
            board.unmakeMove();
            inc.onUnmakeMove(board, m, s);
        }
        const omok::TacticalSummary empty = inc.tacticalSummary(Stone::Black);
        if (!sameSummary(empty, omok::TacticalSummary{})) {
            ++incrementalMismatch;
        }
    }

    EXPECT(positions > 10000);
    EXPECT(fourPositions > 50);       // non-vacuous: real four/five positions were sampled
    EXPECT(nonNormalPositions > 50);  // non-vacuous: real non-Normal statuses were sampled
    EXPECT(equivViolations == 0);
    EXPECT(incrementalMismatch == 0);
    std::cerr << "[info] summary equivalence: positions=" << positions
              << " withFour=" << fourPositions << " nonNormal=" << nonNormalPositions
              << " violations=" << equivViolations << " incMismatch=" << incrementalMismatch
              << '\n';
}

// ---------------------------------------------------------------------------
// 3. findWinningVctInPlace counter-four turn regression.
//    White (attacker) makes an open three; Black owns a closed three that can make a four.
//    After Black's counter-four and White's forced block it is BLACK's move, so Black can
//    simply block the open three: White has no forced win. The old code granted White two
//    consecutive moves (VCF from the open three) and wrongly reported a VCT.
// ---------------------------------------------------------------------------
void testVctCounterFourTurnRegression() {
    omok::WinChecker winChecker{};
    omok::RenjuRuleChecker renju{};
    omok::VcfSearcher searcher(winChecker, renju);

    Board board;
    place(board, {{10, 3}, {10, 4}, {10, 5}}, {{7, 5}, {7, 6}, {10, 2}, {3, 12}});
    omok::VcfLimits limits{};
    limits.maxPlies = 12;
    limits.deadline = omok::Clock::now() + std::chrono::milliseconds(2000);
    limits.maxNodes = 50000ULL;

    const std::vector<Move> candidates = {Move{7, 7}};
    const omok::VcfResult res =
        searcher.findWinningVctInPlace(board, Stone::White, candidates, limits);
    EXPECT(!res.found);
    EXPECT(board.moveCount() == 7);  // board restored
}

// ---------------------------------------------------------------------------
// 4. OpeningBook D4 invariance + legality.
// ---------------------------------------------------------------------------
void testOpeningBook() {
    omok::OpeningBook book;
    omok::RenjuRuleChecker renju{};

    // Transform/inverse round-trip for all symmetries on a grid of points.
    for (int t = 0; t < omok::OpeningBook::kSymmetryCount; ++t) {
        bool allOk = true;
        for (int r = 0; r < omok::kBoardSize; ++r) {
            for (int c = 0; c < omok::kBoardSize; ++c) {
                const Move m{r, c};
                const Move img = omok::OpeningBook::transform(m, t);
                allOk = allOk && img.isValid() &&
                        omok::OpeningBook::inverseTransform(img, t) == m;
            }
        }
        EXPECT(allOk);
    }
    // The 8 images of an asymmetric point are distinct (a genuine D4 action).
    {
        std::vector<Move> images;
        for (int t = 0; t < omok::OpeningBook::kSymmetryCount; ++t) {
            images.push_back(omok::OpeningBook::transform({8, 10}, t));
        }
        bool distinct = true;
        for (std::size_t i = 0; i < images.size(); ++i) {
            for (std::size_t j = i + 1; j < images.size(); ++j) {
                distinct = distinct && !(images[i] == images[j]);
            }
        }
        EXPECT(distinct);
    }

    // Empty board -> centre.
    {
        Board board;
        EXPECT(book.choose(board, Stone::Black, renju) == (Move{7, 7}));
    }

    // Every D4 image of every book position (plies 1..6) answers with the image of the reply.
    std::vector<std::vector<Move>> baseLines = {{{7, 7}}};
    for (const auto& bl : omok::OpeningBook::lines()) {
        baseLines.emplace_back(bl.history.begin(), bl.history.begin() + bl.len);
    }
    for (const auto& line : baseLines) {
        Board base;
        for (std::size_t i = 0; i < line.size(); ++i) {
            base.makeMove(line[i], (i % 2 == 0) ? Stone::Black : Stone::White);
        }
        const Stone mover = (line.size() % 2 == 0) ? Stone::Black : Stone::White;
        const Move baseReply = book.choose(base, mover, renju);
        EXPECT(baseReply.isValid());
        for (int t = 0; t < omok::OpeningBook::kSymmetryCount; ++t) {
            Board img;
            for (std::size_t i = 0; i < line.size(); ++i) {
                img.makeMove(omok::OpeningBook::transform(line[i], t),
                             (i % 2 == 0) ? Stone::Black : Stone::White);
            }
            const Move reply = book.choose(img, mover, renju);
            EXPECT(reply.isValid());
            EXPECT(img.isEmpty(reply));
            EXPECT(reply == omok::OpeningBook::transform(baseReply, t) ||
                   // For lines with residual symmetry the reply may be a symmetric twin:
                   // it must still be the image of the base reply under SOME symmetry that
                   // fixes the line.
                   [&] {
                       for (int u = 0; u < omok::OpeningBook::kSymmetryCount; ++u) {
                           bool fixes = true;
                           for (std::size_t i = 0; i < line.size(); ++i) {
                               fixes = fixes &&
                                       omok::OpeningBook::transform(
                                           omok::OpeningBook::transform(line[i], t), u) ==
                                           omok::OpeningBook::transform(line[i], t);
                           }
                           if (fixes &&
                               omok::OpeningBook::transform(
                                   omok::OpeningBook::transform(baseReply, t), u) == reply) {
                               return true;
                           }
                       }
                       return false;
                   }());
        }
    }

    // Off-centre first move: reply is diagonally adjacent toward the centre and legal.
    {
        Board board;
        board.makeMove({3, 3}, Stone::Black);
        EXPECT(book.choose(board, Stone::White, renju) == (Move{4, 4}));
        Board b2;
        b2.makeMove({12, 3}, Stone::Black);
        EXPECT(book.choose(b2, Stone::White, renju) == (Move{11, 4}));
    }

    // Beyond the book range (7 moves played): no answer.
    {
        Board board;
        const std::vector<Move> seq = {{7, 7}, {6, 7}, {6, 8}, {7, 8}, {8, 9}, {5, 5}, {9, 9}};
        for (std::size_t i = 0; i < seq.size(); ++i) {
            board.makeMove(seq[i], (i % 2 == 0) ? Stone::Black : Stone::White);
        }
        EXPECT(!book.choose(board, Stone::White, renju).isValid());
    }

    // Table integrity: legal replay (no Black forbidden move, reply legal for its mover),
    // no two lines that are D4 images of each other (duplicate or conflicting reply).
    {
        const auto lines = omok::OpeningBook::lines();
        EXPECT(lines.size() >= 40);
        bool replayLegal = true;
        for (const auto& bl : lines) {
            Board b;
            for (int i = 0; i <= bl.len; ++i) {
                const Move m = (i < bl.len) ? bl.history[static_cast<std::size_t>(i)] : bl.reply;
                const Stone who = (i % 2 == 0) ? Stone::Black : Stone::White;
                replayLegal = replayLegal && m.isValid() && b.isEmpty(m) &&
                              !(who == Stone::Black && renju.isForbidden(b, m, who));
                if (!replayLegal) {
                    break;
                }
                b.makeMove(m, who);
            }
        }
        EXPECT(replayLegal);

        bool noOverlap = true;
        for (std::size_t x = 0; x < lines.size(); ++x) {
            for (std::size_t y = x + 1; y < lines.size(); ++y) {
                if (lines[x].len != lines[y].len) {
                    continue;
                }
                for (int t = 0; t < omok::OpeningBook::kSymmetryCount; ++t) {
                    bool same = true;
                    for (int i = 0; i < lines[x].len && same; ++i) {
                        same = omok::OpeningBook::transform(
                                   lines[x].history[static_cast<std::size_t>(i)], t) ==
                               lines[y].history[static_cast<std::size_t>(i)];
                    }
                    noOverlap = noOverlap && !same;
                }
            }
        }
        EXPECT(noOverlap);
    }

    // Standard-pattern geometry (H8 = (7,7), row r = 15 - number): as Black, a direct White
    // reply H9 gets Kagetsu (I9) and a diagonal one gets Hogetsu (I7); then the D4 line
    // H8 H9 I9 I8 -> J7 and the I7 line H8 I9 I7 G9 -> J7 are followed.
    {
        const auto sq = [](char col, int row) { return Move{15 - row, col - 'A'}; };
        const auto play = [&](std::initializer_list<Move> seq) {
            Board b;
            std::size_t i = 0;
            for (const Move m : seq) {
                b.makeMove(m, (i++ % 2 == 0) ? Stone::Black : Stone::White);
            }
            return b;
        };
        EXPECT(sq('H', 8) == (Move{7, 7}));
        EXPECT(book.choose(play({sq('H', 8), sq('H', 9)}), Stone::Black, renju) == sq('I', 9));
        EXPECT(book.choose(play({sq('H', 8), sq('I', 9)}), Stone::Black, renju) == sq('I', 7));
        EXPECT(book.choose(play({sq('H', 8), sq('H', 9), sq('I', 9), sq('I', 8)}), Stone::Black,
                           renju) == sq('J', 7));
        EXPECT(book.choose(play({sq('H', 8), sq('I', 9), sq('I', 7), sq('G', 9)}), Stone::Black,
                           renju) == sq('J', 7));
        // White: D4 -> W4 I8, I7 -> W4 G9 (strongest defences).
        EXPECT(book.choose(play({sq('H', 8), sq('H', 9), sq('I', 9)}), Stone::White, renju) ==
               sq('I', 8));
        EXPECT(book.choose(play({sq('H', 8), sq('I', 9), sq('I', 7)}), Stone::White, renju) ==
               sq('G', 9));
        // A mirrored image (columns flipped) of the D4 line answers with the mirrored reply.
        const auto mir = [](Move m) { return Move{m.r, 14 - m.c}; };
        EXPECT(book.choose(play({mir(sq('H', 8)), mir(sq('H', 9)), mir(sq('I', 9))}),
                           Stone::White, renju) == mir(sq('I', 8)));
    }

    // Unknown ply-2 line: no answer (search takes over).
    {
        Board board;
        place(board, {{7, 7}}, {{3, 3}});
        EXPECT(!book.choose(board, Stone::Black, renju).isValid());
    }
}

// ---------------------------------------------------------------------------
// 5. CLI --level / --no-book parsing.
// ---------------------------------------------------------------------------
bool parse(std::vector<std::string> args, omok::BotConfig& cfg, std::string& err) {
    std::vector<const char*> argv;
    argv.push_back("omok_bot");
    for (const std::string& a : args) {
        argv.push_back(a.c_str());
    }
    return omok::parseBotArgs(static_cast<int>(argv.size()), argv.data(), cfg, err);
}

void testCliLevels() {
    std::string err;

    {
        omok::BotConfig c{};
        EXPECT(parse({}, c, err));
        EXPECT(c.strategy == "best" && c.enableVcf && c.enableBook && c.maxNodes == 0ULL);
    }
    {
        omok::BotConfig c{};
        EXPECT(parse({"--level", "1"}, c, err));
        EXPECT(c.strategy == "vcf" && c.strength == omok::kLevelStrengths[0]);
    }
    {
        omok::BotConfig c{};
        EXPECT(parse({"--level", "2"}, c, err));
        EXPECT(c.strategy == "vcf" && c.strength == omok::kLevelStrengths[1]);
    }
    {
        omok::BotConfig c{};
        EXPECT(parse({"--level", "3"}, c, err));
        EXPECT(c.strategy == "vcf" && c.strength == omok::kLevelStrengths[2]);
    }
    {
        omok::BotConfig c{};
        EXPECT(parse({"--level", "4"}, c, err));
        EXPECT(c.strategy == "vcf" && c.strength == omok::kLevelStrengths[3] && !c.enablePonder);
    }
    {
        omok::BotConfig c{};
        EXPECT(parse({"--time-ms", "300", "--level", "5"}, c, err));  // level 5 resets time
        EXPECT(c.strategy == "vcf" && c.strength == 100 && c.hardTimeMs == 1650 &&
               c.softTimeMs == 900 && c.maxNodes == 0ULL && c.rootTemp == 0.0 &&
               c.rootTopK == 1 && c.missFourBlockProb == 0.0 && c.enablePonder);
    }
    {  // Later options override the preset.
        omok::BotConfig c{};
        EXPECT(parse({"--level", "4", "--nodes", "500", "--time-ms", "400", "--no-book"}, c, err));
        EXPECT(c.maxNodes == 500ULL && c.hardTimeMs == 400 && !c.enableBook);
        EXPECT(c.softTimeMs <= c.hardTimeMs);
    }
    {  // Earlier options are overridden by the preset (parse order).
        omok::BotConfig c{};
        EXPECT(parse({"--nodes", "500", "--level", "4"}, c, err));
        EXPECT(c.maxNodes == omok::computeStrengthParams(omok::kLevelStrengths[3]).maxNodes);
    }
    {  // --strength and --seed parsing.
        omok::BotConfig c{};
        EXPECT(parse({"--strength", "0", "--seed", "42"}, c, err));
        EXPECT(c.strength == 0 && c.seed == 42ULL && !c.enableVcf && !c.enableBook &&
               !c.enablePonder && c.rootTemp > 0.0 && c.rootTopK > 1 &&
               c.missFourBlockProb > 0.0);
    }
    {
        omok::BotConfig c{};
        EXPECT(parse({"--strength", "100"}, c, err));
        EXPECT(c.strength == 100 && c.maxNodes == 0ULL && c.enableVcf && c.enableBook &&
               c.enablePonder && c.rootTemp == 0.0 && c.rootTopK == 1 &&
               c.missFourBlockProb == 0.0 && c.threads == omok::defaultThreadCount() &&
               c.hardTimeMs == 1650 && c.softTimeMs == 900);
    }
    for (const char* bad : {"-1", "101", "abc", ""}) {
        omok::BotConfig c{};
        EXPECT(!parse({"--strength", bad}, c, err));
    }
    {
        omok::BotConfig c{};
        EXPECT(!parse({"--strength"}, c, err));
        EXPECT(!parse({"--seed"}, c, err));
        EXPECT(!parse({"--seed", "-1"}, c, err));
    }
    {
        omok::BotConfig c{};
        EXPECT(parse({"--no-book"}, c, err));
        EXPECT(!c.enableBook && c.enableVcf);
    }
    {
        omok::BotConfig c{};
        EXPECT(parse({"--no-ponder"}, c, err));
        EXPECT(!c.enablePonder);
    }
    for (const char* bad : {"0", "6", "-1", "x", ""}) {
        omok::BotConfig c{};
        EXPECT(!parse({"--level", bad}, c, err));
    }
    {
        omok::BotConfig c{};
        EXPECT(!parse({"--level"}, c, err));
    }

    // --threads parsing and default value.
    {
        omok::BotConfig c{};
        EXPECT(c.threads >= 1);
        EXPECT(c.threads == omok::defaultThreadCount());
        EXPECT(parse({"--threads", "1"}, c, err));
        EXPECT(c.threads == 1);
        EXPECT(parse({"--threads", "4"}, c, err));
        EXPECT(c.threads == 4);
        EXPECT(parse({"--threads", "8"}, c, err));
        EXPECT(c.threads == 8);
        EXPECT(parse({"--threads", "64"}, c, err));
        EXPECT(c.threads == 64);
    }
    {
        omok::BotConfig c{};
        EXPECT(parse({"--level", "5", "--threads", "1"}, c, err));
        EXPECT(c.strategy == "vcf" && c.threads == 1);
    }
    for (const char* bad : {"0", "-1", "65", "abc", ""}) {
        omok::BotConfig c{};
        EXPECT(!parse({"--threads", bad}, c, err));
    }
    {
        omok::BotConfig c{};
        EXPECT(!parse({"--threads"}, c, err));
    }
}

// ---------------------------------------------------------------------------
// 6. Behaviour: book / VCF switches keep the strategy legal and fast.
// ---------------------------------------------------------------------------
void testStrategySwitches() {
    omok::BotConfig cfg{};
    cfg.strategy = "vcf";
    cfg.ttMb = 4;
    omok::WinChecker winChecker{};
    omok::RenjuRuleChecker renju{};
    const omok::EngineDeps deps{winChecker, renju};
    auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);

    auto makeCtx = [](bool book, bool vcf, std::uint64_t nodes) {
        omok::SearchContext ctx{};
        ctx.turnStart = omok::Clock::now();
        ctx.hardTimeMs = 600;
        ctx.softTimeMs = 300;
        ctx.softDeadline = ctx.turnStart + std::chrono::milliseconds(300);
        ctx.deadline = ctx.turnStart + std::chrono::milliseconds(600);
        ctx.maxNodes = nodes;
        ctx.enableBook = book;
        ctx.enableVcf = vcf;
        return ctx;
    };

    {  // Book ON: reply to tengen is the book move.
        Board board;
        board.makeMove({7, 7}, Stone::Black);
        const omok::SearchResult res = strategy->chooseMove(board, Stone::White, makeCtx(true, true, 0));
        EXPECT(res.move == (Move{6, 6}));
    }
    {  // Book OFF: a legal search move.
        Board board;
        board.makeMove({7, 7}, Stone::Black);
        const omok::SearchResult res = strategy->chooseMove(board, Stone::White, makeCtx(false, true, 0));
        EXPECT(res.move.isValid() && board.isEmpty(res.move));
    }
    {  // enableVcf = false: a tactical position still yields the forced defence.
        Board board;
        place(board, {{7, 7}, {7, 8}, {7, 9}, {7, 10}}, {{7, 6}, {3, 3}, {12, 12}});
        const omok::SearchResult res =
            strategy->chooseMove(board, Stone::White, makeCtx(false, false, 1500ULL));
        EXPECT(res.move == (Move{7, 11}));
    }
    {  // Node-limited run respects the cap loosely and stays legal (1T and 4T).
        Board board;
        place(board, {{7, 7}, {8, 8}}, {{7, 8}, {8, 7}});
        for (const int threads : {1, 4}) {
            auto ctx = makeCtx(false, true, 1500ULL);
            ctx.threads = threads;
            const omok::SearchResult res = strategy->chooseMove(board, Stone::Black, ctx);
            EXPECT(res.move.isValid() && board.isEmpty(res.move));
        }
    }
}

void testOpenThreeReplies() {
    const omok::WinChecker win;
    const omok::RenjuRuleChecker renju;
    omok::VcfSearchStrategy search(win, renju,
        std::make_unique<omok::IncrementalPatternEvaluator>(), 1);
    using Access = omok::OpenThreeSearchTestAccess;
    std::array<omok::ScoredMove, omok::kBoardCells> replies{};
    const auto contains = [&](int count, Move m) {
        if (count < 0) {
            return false;
        }
        return std::any_of(replies.begin(), replies.begin() + count,
                           [m](omok::ScoredMove reply) { return reply.move == m; });
    };

    Board board;
    // A solid three needs its adjacent end blocked. A further endpoint alone leaves the
    // opposite continuation open. Both solid and broken counter-fours are forcing replies.
    place(board, {{0, 6}, {1, 6}, {2, 6}}, {{7, 6}, {7, 7}, {7, 8}});
    const auto hash = board.zobristHash();
    EXPECT(Access::replies(search, board, Stone::Black, replies) == 4);
    EXPECT(contains(4, {7, 5}));
    EXPECT(contains(4, {7, 9}));
    EXPECT(contains(4, {3, 6}));
    EXPECT(contains(4, {4, 6}));
    EXPECT(board.zobristHash() == hash && board.moveCount() == 6);

    // For a broken three, both eventual five endpoints and the gap stop the open-four trial.
    board.clear();
    place(board, {}, {{7, 6}, {7, 8}, {7, 9}});
    EXPECT(Access::replies(search, board, Stone::Black, replies) == 3);
    EXPECT(contains(3, {7, 5}));
    EXPECT(contains(3, {7, 7}));
    EXPECT(contains(3, {7, 10}));

    // Black's edge three has just one geometric continuation, and that continuation is 4-4.
    board.clear();
    place(board, {{7, 1}, {7, 2}, {7, 3}, {4, 4}, {5, 4}, {6, 4}}, {{3, 4}});
    EXPECT(renju.checkForbidden(board, {7, 4}, Stone::Black) == omok::ForbiddenType::DoubleFour);
    EXPECT(Access::replies(search, board, Stone::White, replies) == -1);

    // Black cannot use the left block because it makes an overline in the perpendicular line.
    board.clear();
    place(board, {{4, 5}, {5, 5}, {6, 5}, {8, 5}, {9, 5}},
          {{3, 5}, {10, 5}, {7, 6}, {7, 7}, {7, 8}});
    EXPECT(renju.checkForbidden(board, {7, 5}, Stone::Black) == omok::ForbiddenType::Overline);
    EXPECT(Access::replies(search, board, Stone::Black, replies) == 1);
    EXPECT(contains(1, {7, 9}));

    // Forbidding the right block as well leaves no counter-four, five, or block. A quiet move
    // must lose four plies from here, rather than reverting to the unrestricted move loop.
    place(board, {{4, 9}, {5, 9}, {6, 9}, {8, 9}, {9, 9}}, {{3, 9}, {10, 9}});
    EXPECT(renju.checkForbidden(board, {7, 9}, Stone::Black) == omok::ForbiddenType::Overline);
    EXPECT(Access::replies(search, board, Stone::Black, replies) == 0);
    if (Access::searchesEmptyReplyAsMate(search)) {
        EXPECT(Access::score(search, board, Stone::Black) ==
               -(omok::TranspositionTable::kMateScore - 5));
    }
}

// 8. Continuous strength knob invariants:
//    - Immediate 5-in-a-row is ALWAYS played, even at strength 0 across many seeds.
//    - Forbidden moves are NEVER played by Black, even at strength 0 (including missed-4 mode).
//    - strength 100 matches the default deterministic engine choice identically.
// ---------------------------------------------------------------------------
void testStrengthKnob() {
    omok::RuleConfig rc{};
    omok::WinChecker win(rc);
    omok::RenjuRuleChecker renju(rc);

    auto makeCtx = [](const omok::BotConfig& cfg, int turnNumber) {
        omok::SearchContext ctx{};
        const auto now = omok::Clock::now();
        ctx.turnStart = now;
        ctx.hardTimeMs = cfg.hardTimeMs;
        ctx.softTimeMs = cfg.softTimeMs;
        ctx.threads = cfg.threads;
        ctx.softDeadline = now + std::chrono::milliseconds(cfg.softTimeMs);
        ctx.deadline = now + std::chrono::milliseconds(cfg.hardTimeMs);
        ctx.maxNodes = cfg.maxNodes;
        ctx.enableVcf = cfg.enableVcf;
        ctx.enableBook = cfg.enableBook;
        ctx.rootTemp = cfg.rootTemp;
        ctx.rootTopK = cfg.rootTopK;
        ctx.missFourBlockProb = cfg.missFourBlockProb;
        ctx.seed = cfg.seed;
        ctx.turnNumber = turnNumber;
        return ctx;
    };

    // (a) Immediate 5-in-a-row MUST always be played, even at strength 0.
    {
        Board b;
        place(b, {{7, 4}, {7, 5}, {7, 6}, {7, 7}}, {{8, 4}, {8, 5}, {8, 6}, {8, 7}});
        omok::BotConfig cfg{};
        EXPECT(omok::applyStrengthPreset(cfg, 0));
        auto strat = std::make_unique<omok::VcfSearchStrategy>(
            win, renju, std::make_unique<omok::IncrementalPatternEvaluator>(rc), 4);
        for (std::uint64_t seed = 1ULL; seed <= 40ULL; ++seed) {
            cfg.seed = seed;
            const auto res = strat->chooseMove(b, Stone::Black, makeCtx(cfg, 9));
            EXPECT(res.move.isValid() && win.wouldWin(b, res.move, Stone::Black));
        }
        for (std::uint64_t seed = 1ULL; seed <= 40ULL; ++seed) {
            cfg.seed = seed;
            const auto res = strat->chooseMove(b, Stone::White, makeCtx(cfg, 10));
            EXPECT(res.move.isValid() && win.wouldWin(b, res.move, Stone::White));
        }
    }

    // (b) Forbidden moves are NEVER played at strength 0 (normal sampling & missed-4 mode).
    {
        Board b;
        // Black has a 3-3 forbidden point at (7,7), plus White has a closed 4 requiring (3,7) block.
        place(b, {{7, 5}, {7, 6}, {5, 7}, {6, 7}},
              {{3, 3}, {3, 4}, {3, 5}, {3, 6}, {3, 2}});
        EXPECT(renju.isForbidden(b, Move{7, 7}, Stone::Black));
        omok::BotConfig cfg{};
        EXPECT(omok::applyStrengthPreset(cfg, 0));
        auto strat = std::make_unique<omok::VcfSearchStrategy>(
            win, renju, std::make_unique<omok::IncrementalPatternEvaluator>(rc), 4);
        int blockedCount = 0;
        int missedCount = 0;
        for (std::uint64_t seed = 1ULL; seed <= 60ULL; ++seed) {
            cfg.seed = seed;
            const auto res = strat->chooseMove(b, Stone::Black, makeCtx(cfg, 10));
            EXPECT(res.move.isValid() && b.isEmpty(res.move));
            EXPECT(!renju.isForbidden(b, res.move, Stone::Black));
            if (res.move == Move{3, 7}) {
                ++blockedCount;
            } else {
                ++missedCount;
            }
        }
        // With missFourBlockProb=0.45 at s=0 over 60 seeds, both blocking and missing should occur.
        EXPECT(blockedCount > 0);
        EXPECT(missedCount > 0);
    }

    // (c) strength 100 == default deterministic engine choice (identical move/score/nodes/pv).
    {
        Board b;
        place(b, {{7, 7}, {6, 8}, {8, 6}, {6, 6}}, {{7, 8}, {8, 8}, {5, 9}, {9, 5}});
        omok::BotConfig defCfg{};
        defCfg.threads = 1;
        defCfg.maxNodes = 4000ULL;

        omok::BotConfig s100Cfg{};
        EXPECT(omok::applyStrengthPreset(s100Cfg, 100));
        s100Cfg.threads = 1;
        s100Cfg.maxNodes = 4000ULL;

        auto stratDef = std::make_unique<omok::VcfSearchStrategy>(
            win, renju, std::make_unique<omok::IncrementalPatternEvaluator>(rc), 4);
        auto stratS100 = std::make_unique<omok::VcfSearchStrategy>(
            win, renju, std::make_unique<omok::IncrementalPatternEvaluator>(rc), 4);

        const auto rDef = stratDef->chooseMove(b, Stone::Black, makeCtx(defCfg, 9));
        const auto rS100 = stratS100->chooseMove(b, Stone::Black, makeCtx(s100Cfg, 9));
        EXPECT(rDef.move == rS100.move);
        EXPECT(rDef.stats.score == rS100.stats.score);
        EXPECT(rDef.stats.nodes == rS100.stats.nodes);
        EXPECT(rDef.stats.pv == rS100.stats.pv);
    }
}

}  // namespace

int main() {
    testTacticalSummaryBasics();
    testSummaryGeneratorEquivalence();
    testVctCounterFourTurnRegression();
    testOpeningBook();
    testCliLevels();
    testStrategySwitches();
    testOpenThreeReplies();
    testStrengthKnob();

    std::cout << "test_exp009: passed=" << gPassed << " failed=" << gFailed << '\n';
    return gFailed == 0 ? 0 : 1;
}
