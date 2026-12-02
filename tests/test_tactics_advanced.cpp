#include <chrono>
#include <iostream>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

#include "omok/board.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/strategy_factory.hpp"
#include "omok/vcf_search.hpp"
#include "omok/win_checker.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void check(bool condition, const char* expr, int line) {
    if (condition) {
        ++gPassed;
    } else {
        ++gFailed;
        std::cerr << "[FAIL] test_tactics_advanced.cpp:" << line << " -> " << expr << '\n';
    }
}

#define EXPECT(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

omok::SearchContext makeCtx(int hardMs = 1650, int softMs = 900, int turn = 12) {
    omok::SearchContext ctx{};
    ctx.turnStart = omok::Clock::now();
    ctx.hardTimeMs = hardMs;
    ctx.softTimeMs = softMs;
    ctx.softDeadline = ctx.turnStart + std::chrono::milliseconds(softMs);
    ctx.deadline = ctx.turnStart + std::chrono::milliseconds(hardMs);
    ctx.turnNumber = turn;
    return ctx;
}

omok::Board buildSixPlyBlackVcfBoard() {
    omok::Board b;
    // Step 1 (Row 7): A1=(7,7) -> forced D1=(7,8)
    b.makeMove({7, 3}, omok::Stone::White);
    b.makeMove({7, 4}, omok::Stone::Black);
    b.makeMove({7, 5}, omok::Stone::Black);
    b.makeMove({7, 6}, omok::Stone::Black);

    // Step 2 (Col 7): W(5,7), B(6,7), [A1=7,7], B(8,7) -> A2=(9,7) -> forced D2=(10,7)
    b.makeMove({5, 7}, omok::Stone::White);
    b.makeMove({6, 7}, omok::Stone::Black);
    b.makeMove({8, 7}, omok::Stone::Black);

    // Step 3 (Row 9): [A2=9,7], B(9,8), B(9,9) -> A3=(9,6) or (9,10) makes Open Four!
    b.makeMove({9, 8}, omok::Stone::Black);
    b.makeMove({9, 9}, omok::Stone::Black);

    // Block incidental diagonals so no shorter 6-ply shortcut exists.
    b.makeMove({6, 5}, omok::Stone::White);
    b.makeMove({10, 9}, omok::Stone::White);
    b.makeMove({8, 9}, omok::Stone::White);

    // White open-3 distraction elsewhere so Black MUST execute the 6-ply VCF.
    b.makeMove({2, 5}, omok::Stone::White);
    b.makeMove({2, 6}, omok::Stone::White);
    b.makeMove({2, 7}, omok::Stone::White);
    return b;
}

omok::Board buildEightPlyBlackVcfBoard() {
    omok::Board b;
    // Step 1 (Row 7): A1=(7,7) -> forced D1=(7,8)
    b.makeMove({7, 3}, omok::Stone::White);
    b.makeMove({7, 4}, omok::Stone::Black);
    b.makeMove({7, 5}, omok::Stone::Black);
    b.makeMove({7, 6}, omok::Stone::Black);

    // Step 2 (Col 7): W(5,7), B(6,7), [A1=7,7], B(8,7) -> A2=(9,7) -> forced D2=(10,7)
    b.makeMove({5, 7}, omok::Stone::White);
    b.makeMove({6, 7}, omok::Stone::Black);
    b.makeMove({8, 7}, omok::Stone::Black);

    // Step 3 (Row 9): W(9,6), [A2=9,7], B(9,8), B(9,9) -> A3=(9,10) -> forced D3=(9,11)
    b.makeMove({9, 6}, omok::Stone::White);
    b.makeMove({9, 8}, omok::Stone::Black);
    b.makeMove({9, 9}, omok::Stone::Black);

    // Step 4 (Col 10): B(7,10), B(8,10), [A3=9,10] -> A4=(6,10) or (10,10) makes Open Four!
    b.makeMove({7, 10}, omok::Stone::Black);
    b.makeMove({8, 10}, omok::Stone::Black);

    // Block incidental diagonals so no shorter 6-ply shortcut exists.
    b.makeMove({6, 5}, omok::Stone::White);
    b.makeMove({10, 9}, omok::Stone::White);
    b.makeMove({8, 9}, omok::Stone::White);

    // White open-3 distraction elsewhere.
    b.makeMove({2, 5}, omok::Stone::White);
    b.makeMove({2, 6}, omok::Stone::White);
    b.makeMove({2, 7}, omok::Stone::White);
    return b;
}

omok::Board buildTwelvePlyBlackVcfBoard() {
    omok::Board b;
    // Step 1 (Row 7): W(7,0), B(7,1..3) -> A1=(7,4), D1=(7,5)
    b.makeMove({7, 0}, omok::Stone::White);
    b.makeMove({7, 1}, omok::Stone::Black);
    b.makeMove({7, 2}, omok::Stone::Black);
    b.makeMove({7, 3}, omok::Stone::Black);

    // Step 2 (Col 4): W(5,4), B(6,4), [A1=7,4], B(8,4) -> A2=(9,4), D2=(10,4)
    b.makeMove({5, 4}, omok::Stone::White);
    b.makeMove({6, 4}, omok::Stone::Black);
    b.makeMove({8, 4}, omok::Stone::Black);

    // Step 3 (Row 9): W(9,3), [A2=9,4], B(9,5), B(9,6) -> A3=(9,7), D3=(9,8)
    b.makeMove({9, 3}, omok::Stone::White);
    b.makeMove({9, 5}, omok::Stone::Black);
    b.makeMove({9, 6}, omok::Stone::Black);

    // Step 4 (Col 7, UP): W(11,7), B(10,7), [A3=9,7], B(8,7) -> A4=(7,7), D4=(6,7)
    b.makeMove({11, 7}, omok::Stone::White);
    b.makeMove({10, 7}, omok::Stone::Black);
    b.makeMove({8, 7}, omok::Stone::Black);

    // Step 5 (Row 7): W(7,6), [A4=7,7], B(7,8), B(7,9) -> A5=(7,10), D5=(7,11)
    b.makeMove({7, 6}, omok::Stone::White);
    b.makeMove({7, 8}, omok::Stone::Black);
    b.makeMove({7, 9}, omok::Stone::Black);

    // Step 6 (Col 10): B(5,10), B(6,10), [A5=7,10] -> A6=(4,10) or (8,10) makes Open Four!
    b.makeMove({5, 10}, omok::Stone::Black);
    b.makeMove({6, 10}, omok::Stone::Black);

    // Neutralize incidental diagonals so NO shorter shortcut exists.
    b.makeMove({6, 2}, omok::Stone::White);
    b.makeMove({10, 6}, omok::Stone::White);
    b.makeMove({6, 9}, omok::Stone::White);
    b.makeMove({10, 5}, omok::Stone::White);
    b.makeMove({8, 5}, omok::Stone::White);

    // White open-3 distraction elsewhere.
    b.makeMove({1, 5}, omok::Stone::White);
    b.makeMove({1, 6}, omok::Stone::White);
    b.makeMove({1, 7}, omok::Stone::White);
    return b;
}


using omok::Board;
using omok::Move;
using omok::Stone;

void placeAll(Board& b, Stone s, const std::vector<Move>& moves) {
    for (const Move m : moves) {
        EXPECT(b.makeMove(m, s));
    }
}

omok::VcfLimits vcfLimits(int plies = 20, std::uint64_t nodes = 250000ULL) {
    omok::VcfLimits l{};
    l.maxPlies = plies;
    l.maxNodes = nodes;
    return l;
}

omok::VcfResult runVct(const Board& board, Stone attacker, const std::vector<Move>& cands,
                       int vctDepth, std::uint64_t nodes = 200000ULL) {
    omok::WinChecker win{};
    omok::RenjuRuleChecker renju{};
    omok::VcfSearcher searcher(win, renju);
    omok::VcfLimits l{};
    l.maxPlies = 10;
    l.maxNodes = nodes;
    l.maxVctDepth = vctDepth;
    Board copy = board;
    const omok::VcfResult res = searcher.findWinningVctInPlace(copy, attacker, cands, l);
    EXPECT(copy.moveCount() == board.moveCount());  // board restored
    return res;
}

// (a) A defender block that itself makes a four is not a dead end: the attacker blocks that four
// and continues when the forced block is a winning move.
void testVcfDefenderBlockMakesFour() {
    omok::WinChecker win{};
    omok::RenjuRuleChecker renju{};
    omok::VcfSearcher searcher(win, renju);

    auto build = [](bool withDiagonalPartner) {
        Board b;
        // White row 7 closed four-to-be: B(7,3) O(7,4..6) -> A=(7,7), forced block D=(7,8).
        placeAll(b, Stone::Black, {{7, 3}});
        placeAll(b, Stone::White, {{7, 4}, {7, 5}, {7, 6}});
        // Black column 8 closed three: D=(7,8) makes a Black four whose only cell is G=(8,8).
        placeAll(b, Stone::White, {{3, 8}});
        placeAll(b, Stone::Black, {{4, 8}, {5, 8}, {6, 8}});
        // White diagonal (6,6) . . (9,9): with A=(7,7), G=(8,8) becomes a White OPEN four.
        placeAll(b, Stone::White, {{6, 6}});
        if (withDiagonalPartner) {
            placeAll(b, Stone::White, {{9, 9}});
        }
        return b;
    };

    {
        Board b = build(true);
        omok::Move w{};
        EXPECT(!searcher.hasImmediateWin(b, Stone::White, w));
        EXPECT(!searcher.hasImmediateWin(b, Stone::Black, w));
        searcher.newTurn();
        const omok::VcfResult res = searcher.findWinningVcf(b, Stone::White, vcfLimits());
        EXPECT(res.found);
        EXPECT(res.firstMove == Move(7, 7));
        EXPECT(res.pv.size() >= 3U);
        if (res.pv.size() >= 3U) {
            EXPECT(res.pv[1] == Move(7, 8));  // forced block that makes the Black four
            EXPECT(res.pv[2] == Move(8, 8));  // attacker's counter-block = open four
        }
    }
    {
        // Counter-example: without the diagonal partner the counter-block is only a quiet stone.
        Board b = build(false);
        searcher.newTurn();
        EXPECT(!searcher.findWinningVcf(b, Stone::White, vcfLimits()).found);
    }
    {
        // Counter-example: the Black four would be OPEN (top end free) -> White cannot block it.
        Board b;
        placeAll(b, Stone::Black, {{7, 3}});
        placeAll(b, Stone::White, {{7, 4}, {7, 5}, {7, 6}, {6, 6}, {9, 9}});
        placeAll(b, Stone::Black, {{4, 8}, {5, 8}, {6, 8}});
        searcher.newTurn();
        EXPECT(!searcher.findWinningVcf(b, Stone::White, vcfLimits()).found);
    }
}

// Shared fixtures for the VCT tests: White double-three at (7,7); Black has far-away closed threes
// (counter-four resources) that are harmless because every forced reply is a dead block.
Board buildWhiteDoubleThree(int closedBlackThrees, bool blackOpenThree, bool secondWhiteThree) {
    Board b;
    placeAll(b, Stone::White, {{7, 5}, {7, 6}});
    if (secondWhiteThree) {
        placeAll(b, Stone::White, {{5, 7}, {6, 7}});
    }
    if (closedBlackThrees >= 1) {
        placeAll(b, Stone::White, {{1, 0}});
        placeAll(b, Stone::Black, {{1, 1}, {1, 2}, {1, 3}});
    }
    if (closedBlackThrees >= 2) {
        placeAll(b, Stone::White, {{13, 0}});
        placeAll(b, Stone::Black, {{13, 1}, {13, 2}, {13, 3}});
    }
    if (blackOpenThree) {
        placeAll(b, Stone::Black, {{11, 6}, {11, 7}, {11, 8}});
    }
    return b;
}

// (b)(c) Counter-fours: any number of them, and a forced block that is not itself a four, must be
// handled by re-entering the defender node instead of giving up.
void testVctCounterFourGeneralization() {
    const std::vector<Move> cands = {{7, 7}};

    // Baseline: double three, no Black resources at all.
    {
        Board b = buildWhiteDoubleThree(0, false, true);
        placeAll(b, Stone::Black, {{12, 12}});  // keep moveCount >= 5
        const omok::VcfResult res = runVct(b, Stone::White, cands, 1);
        EXPECT(res.found);
        EXPECT(res.firstMove == Move(7, 7));
    }
    // (c) one Black closed three = 2 counter-four moves; White's forced block is a quiet stone.
    {
        Board b = buildWhiteDoubleThree(1, false, true);
        const omok::VcfResult res = runVct(b, Stone::White, cands, 1);
        EXPECT(res.found);
        EXPECT(res.firstMove == Move(7, 7));
    }
    // (b) two closed threes = 4 counter-four moves (> 2 used to be skipped outright).
    {
        Board b = buildWhiteDoubleThree(2, false, true);
        omok::WinChecker win{};
        omok::RenjuRuleChecker renju{};
        omok::VcfSearcher searcher(win, renju);
        EXPECT(searcher.collectFourCreatingMoves(b, Stone::Black).size() > 2U);
        const omok::VcfResult res = runVct(b, Stone::White, cands, 1);
        EXPECT(res.found);
        EXPECT(res.firstMove == Move(7, 7));
    }
    // Counter-example: a single open three is blocked by one defender stone.
    {
        Board b = buildWhiteDoubleThree(2, false, false);
        EXPECT(!runVct(b, Stone::White, cands, 3).found);
    }
    // Counter-example: Black owns an open three; its open-four reply beats White's slow 3-3.
    {
        Board b = buildWhiteDoubleThree(2, true, true);
        EXPECT(!runVct(b, Stone::White, cands, 3).found);
    }
}

// (d) White open three whose every Black defence square is a forbidden point is a won trap.
void testVctWhiteThreeAllDefensesForbidden() {
    // White (7,1),(7,2) + (7,3) = open three whose only open-four move is (7,4). Black's blocks are
    // (7,0), (7,4) and (7,5); each is made an overline point with a gapped Black line.
    auto build = [](bool overline74) {
        Board b;
        placeAll(b, Stone::Black, {{4, 0}, {5, 0}, {6, 0}, {8, 0}, {9, 0}});  // (7,0): column
        placeAll(b, Stone::Black, {{4, 5}, {5, 5}, {6, 5}, {8, 5}, {9, 5}});  // (7,5): column
        if (overline74) {
            placeAll(b, Stone::Black, {{4, 1}, {5, 2}, {6, 3}, {9, 6}});  // (7,4): diagonal
        }
        placeAll(b, Stone::White, {{7, 1}, {7, 2}});
        placeAll(b, Stone::Black, {{7, 6}, {7, 7}});
        return b;
    };
    omok::RenjuRuleChecker renju{};
    const std::vector<Move> cands = {{7, 3}};
    {
        Board b = build(true);
        EXPECT(renju.isForbidden(b, {7, 0}, Stone::Black));
        EXPECT(renju.isForbidden(b, {7, 4}, Stone::Black));
        EXPECT(renju.isForbidden(b, {7, 5}, Stone::Black));
        const omok::VcfResult res = runVct(b, Stone::White, cands, 1);
        EXPECT(res.found);
        EXPECT(res.firstMove == Move(7, 3));
    }
    {
        // Counter-example: (7,4) is a legal block, so the open three is simply defended.
        Board b = build(false);
        EXPECT(!renju.isForbidden(b, {7, 4}, Stone::Black));
        EXPECT(renju.isForbidden(b, {7, 0}, Stone::Black));
        EXPECT(renju.isForbidden(b, {7, 5}, Stone::Black));
        EXPECT(!runVct(b, Stone::White, cands, 3).found);
    }
}

Board buildGame2Move13() {
    // Second recorded game, Black (the opponent) to play move 13.
    const std::vector<Move> moves = {{7, 7}, {6, 6}, {5, 7}, {6, 7}, {6, 8}, {8, 6},
                                     {4, 6}, {7, 9}, {5, 8}, {5, 6}, {7, 8}, {8, 8}};
    Board b;
    for (std::size_t i = 0; i < moves.size(); ++i) {
        EXPECT(b.makeMove(moves[i], i % 2 == 0 ? Stone::Black : Stone::White));
    }
    return b;
}

// (e) Multi-step VCT: the recorded game-2 position needs two non-four threat levels.
void testMultiStepVct() {
    omok::WinChecker win{};
    omok::RenjuRuleChecker renju{};
    const Board b = buildGame2Move13();
    const std::vector<Move> cands = {{4, 8}};

    EXPECT(!runVct(b, Stone::Black, cands, 0).found);
    EXPECT(!runVct(b, Stone::Black, cands, 1).found);  // one threat level is not enough

    const auto t0 = omok::Clock::now();
    const omok::VcfResult res = runVct(b, Stone::Black, cands, 3);
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(omok::Clock::now() - t0).count();
    EXPECT(res.found);
    EXPECT(ms < 1000);
    if (!res.found) {
        return;
    }
    EXPECT(b.isEmpty(res.firstMove));
    EXPECT(!renju.isForbidden(b, res.firstMove, Stone::Black));

    // Soundness cross-check: every legal White reply must still lose to a fresh VCT/VCF search.
    omok::VcfSearcher verifier(win, renju);
    Board after = b;
    EXPECT(after.makeMove(res.firstMove, Stone::Black));
    int replies = 0;
    int refuted = 0;
    for (int r = 0; r < omok::kBoardSize; ++r) {
        for (int c = 0; c < omok::kBoardSize; ++c) {
            if (!after.isEmpty(r, c)) {
                continue;
            }
            ++replies;
            Board sim = after;
            EXPECT(sim.makeMove({r, c}, Stone::White));
            omok::Move w{};
            if (verifier.hasImmediateWin(sim, Stone::White, w)) {
                // White four: Black must block its unique cell, then keep winning.
                if (renju.isForbidden(sim, w, Stone::Black)) {
                    continue;
                }
                EXPECT(sim.makeMove(w, Stone::Black));
            }
            verifier.newTurn();
            omok::VcfLimits l{};
            l.maxPlies = 10;
            l.maxNodes = 400000ULL;
            l.maxVctDepth = 3;
            const omok::VcfResult again =
                verifier.findWinningVctInPlace(sim, Stone::Black, {res.firstMove}, l);
            if (again.found) {
                ++refuted;
            }
        }
    }
    EXPECT(replies > 100);
    EXPECT(refuted == replies);

    // Counter-example: White owns an open three elsewhere -> a slow Black threat chain loses.
    {
        Board c = b;
        placeAll(c, Stone::White, {{12, 2}, {12, 3}, {12, 4}});
        EXPECT(!runVct(c, Stone::Black, cands, 3).found);
    }
}

Board buildFromMoves(const char* text) {
    Board b;
    std::istringstream in(text);
    int r = 0;
    int c = 0;
    char comma = 0;
    while (in >> r >> comma >> c) {
        EXPECT(b.makeMove({r, c}, b.moveCount() % 2 == 0 ? Stone::Black : Stone::White));
    }
    return b;
}

omok::VcfResult runDfpn(const Board& board, Stone attacker, int vctDepth, bool quiet,
                        std::uint64_t nodes = 400000ULL) {
    omok::WinChecker win{};
    omok::RenjuRuleChecker renju{};
    omok::VcfSearcher searcher(win, renju);
    omok::VcfLimits l{};
    l.maxPlies = 10;
    l.maxNodes = nodes;
    l.maxVctDepth = vctDepth;
    l.useDfpn = true;
    l.enableQuietVcfThreats = quiet;
    Board copy = board;
    const omok::VcfResult res = searcher.findWinningVctInPlace(copy, attacker, {}, l);
    EXPECT(copy.moveCount() == board.moveCount());  // board restored
    return res;
}

// Every legal defender reply after the proven first move must still lose to a fresh df-pn proof
// (the defender may have to be answered first when its reply makes a four).
void expectAllRepliesStillProven(const Board& b, Stone attacker, Move first, int vctDepth) {
    omok::WinChecker win{};
    omok::RenjuRuleChecker renju{};
    omok::VcfSearcher verifier(win, renju);
    const Stone defender = omok::opposite(attacker);
    Board after = b;
    EXPECT(after.makeMove(first, attacker));
    int replies = 0;
    int proven = 0;
    for (int r = 0; r < omok::kBoardSize; ++r) {
        for (int c = 0; c < omok::kBoardSize; ++c) {
            if (!after.isEmpty(r, c) || renju.isForbidden(after, {r, c}, defender)) {
                continue;
            }
            Board sim = after;
            EXPECT(sim.makeMove({r, c}, defender));
            if (win.checkWin(sim, {r, c}, defender)) {
                ++replies;  // the defender would win: counted as an unproven reply
                continue;
            }
            ++replies;
            omok::Move w{};
            if (verifier.hasImmediateWin(sim, attacker, w)) {
                ++proven;
                continue;
            }
            if (verifier.hasImmediateWin(sim, defender, w)) {
                if (renju.isForbidden(sim, w, attacker)) {
                    ++proven;  // unblockable four for a forbidden attacker is not claimed
                    continue;
                }
                EXPECT(sim.makeMove(w, attacker));
            }
            verifier.newTurn();
            omok::VcfLimits l{};
            l.maxPlies = 10;
            l.maxNodes = 400000ULL;
            l.maxVctDepth = vctDepth;
            l.useDfpn = true;
            if (verifier.findWinningVctInPlace(sim, attacker, {first}, l).found) {
                ++proven;
            }
        }
    }
    EXPECT(replies > 100);
    EXPECT(proven == replies);
}

// df-pn VCT: recorded positions, quiet VCF-threat moves, and soundness counter-examples.
void testDfpnVct() {
    omok::RenjuRuleChecker renju{};

    // Game 2, move 13 (Black to play): multi-step VCT; one threat level is not enough.
    {
        const Board b = buildGame2Move13();
        EXPECT(!runDfpn(b, Stone::Black, 0, false).found);
        const omok::VcfResult res = runDfpn(b, Stone::Black, 3, false);
        EXPECT(res.found);
        if (res.found) {
            EXPECT(b.isEmpty(res.firstMove));
            EXPECT(!renju.isForbidden(b, res.firstMove, Stone::Black));
            expectAllRepliesStillProven(b, Stone::Black, res.firstMove, 3);
        }
        // Counter-example: White owns an open three elsewhere -> a slow Black chain loses.
        Board c = b;
        placeAll(c, Stone::White, {{12, 2}, {12, 3}, {12, 4}});
        EXPECT(!runDfpn(c, Stone::Black, 3, true).found);
    }

    // Game 1 after move 41 (White to play): a 17-ply VCT that cost ~1.1s in the legacy search.
    {
        const Board b = buildFromMoves(
            "7,7 8,8 7,9 7,5 6,9 8,9 7,8 7,10 8,7 5,10 6,7 5,7 9,8 9,6 5,9 7,6 4,10 6,8 4,9 3,9 "
            "4,8 4,7 6,10 3,7 6,11 4,11 3,10 2,7 1,7 8,12 2,11 5,8 2,12 8,11 8,10 8,6 6,6 10,6 "
            "11,6 10,8 6,4");
        EXPECT(b.moveCount() == 41);
        const omok::VcfResult res = runDfpn(b, Stone::White, 3, true);
        EXPECT(res.found);
        if (res.found) {
            EXPECT(b.isEmpty(res.firstMove));
            expectAllRepliesStillProven(b, Stone::White, res.firstMove, 3);
        }
    }

    // A win only reachable by a quiet move that creates a pass-VCF threat.
    {
        const Board b = buildFromMoves("7,7 8,6 8,5 8,9 10,6 6,9 7,9 7,8 9,7");
        EXPECT(!runDfpn(b, Stone::White, 3, false).found);
        const omok::VcfResult res = runDfpn(b, Stone::White, 3, true);
        EXPECT(res.found);
        if (res.found) {
            EXPECT(b.isEmpty(res.firstMove));
            expectAllRepliesStillProven(b, Stone::White, res.firstMove, 3);
        }
    }

    // White double-three whose forced blocks are Black forbidden points (renju rule path).
    {
        Board b = buildWhiteDoubleThree(2, false, true);
        EXPECT(runDfpn(b, Stone::White, 1, true).found);
        // Counter-example: Black owns an open three; its open-four reply beats White's slow 3-3.
        Board c = buildWhiteDoubleThree(2, true, true);
        EXPECT(!runDfpn(c, Stone::White, 3, true).found);
        // Counter-example: a single open three is simply blocked.
        Board d = buildWhiteDoubleThree(2, false, false);
        EXPECT(!runDfpn(d, Stone::White, 3, true).found);
    }
}

// (f) The four-candidate buffer holds every empty cell, so sorting always precedes any cut.
void testVcfCandidateBufferNeverTruncates() {
    static_assert(omok::VcfSearcher::kMaxFourCands >= static_cast<std::size_t>(omok::kBoardCells));
    EXPECT(omok::VcfSearcher::kMaxFourCands >= static_cast<std::size_t>(omok::kBoardCells));
}

void testBasicTacticsOnV4() {
    omok::BotConfig cfg{};
    cfg.ttMb = 4;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);

    // 1. Opening move 0 -> (7, 7) and move 1 -> classical diagonal (6, 6).
    {
        omok::Board b;
        const auto m0 = strategy->chooseMove(b, omok::Stone::Black, makeCtx(1650, 900, 1));
        EXPECT(m0.move == omok::Move{7, 7});
        b.makeMove(m0.move, omok::Stone::Black);

        const auto m1 = strategy->chooseMove(b, omok::Stone::White, makeCtx(1650, 900, 2));
        EXPECT(m1.move == omok::Move{6, 6});
        EXPECT(!renju.isForbidden(b, m1.move, omok::Stone::White));
    }

    // 2. Immediate Black exact 5 win.
    {
        omok::Board b;
        b.makeMove({7, 5}, omok::Stone::Black);
        b.makeMove({7, 6}, omok::Stone::Black);
        b.makeMove({7, 8}, omok::Stone::Black);
        b.makeMove({7, 9}, omok::Stone::Black);
        b.makeMove({0, 0}, omok::Stone::White);
        b.makeMove({0, 1}, omok::Stone::White);
        b.makeMove({0, 2}, omok::Stone::White);
        b.makeMove({0, 3}, omok::Stone::White);

        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx());
        EXPECT(res.move == omok::Move{7, 7});
    }

    // 3. Defend opponent 4.
    {
        omok::Board b;
        b.makeMove({7, 5}, omok::Stone::White);
        b.makeMove({7, 6}, omok::Stone::White);
        b.makeMove({7, 8}, omok::Stone::White);
        b.makeMove({7, 9}, omok::Stone::White);
        b.makeMove({3, 3}, omok::Stone::Black);
        b.makeMove({3, 4}, omok::Stone::Black);
        b.makeMove({3, 5}, omok::Stone::Black);

        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx());
        EXPECT(res.move == omok::Move{7, 7});
    }

    // 4. Forbidden defense fallback (defense cell is Black 3-3 forbidden -> no crash, legal move).
    {
        omok::Board b;
        b.makeMove({7, 5}, omok::Stone::White);
        b.makeMove({7, 6}, omok::Stone::White);
        b.makeMove({7, 8}, omok::Stone::White);
        b.makeMove({7, 9}, omok::Stone::White);
        b.makeMove({5, 7}, omok::Stone::Black);
        b.makeMove({6, 7}, omok::Stone::Black);
        b.makeMove({5, 5}, omok::Stone::Black);
        b.makeMove({6, 6}, omok::Stone::Black);

        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleThree);

        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx());
        EXPECT(omok::Board::isInBounds(res.move));
        EXPECT(b.isEmpty(res.move));
        EXPECT(res.move != omok::Move{7, 7});
        EXPECT(!renju.isForbidden(b, res.move, omok::Stone::Black));
    }

    // 5. Black avoids forbidden 4-4 spot.
    {
        omok::Board b;
        b.makeMove({7, 4}, omok::Stone::Black);
        b.makeMove({7, 5}, omok::Stone::Black);
        b.makeMove({7, 6}, omok::Stone::Black);
        b.makeMove({4, 7}, omok::Stone::Black);
        b.makeMove({5, 7}, omok::Stone::Black);
        b.makeMove({6, 7}, omok::Stone::Black);
        b.makeMove({0, 0}, omok::Stone::White);

        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleFour);

        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx());
        EXPECT(omok::Board::isInBounds(res.move));
        EXPECT(b.isEmpty(res.move));
        EXPECT(!renju.isForbidden(b, res.move, omok::Stone::Black));
    }
}

void testVcfSafetyGuardOpponentHasFour() {
    omok::RuleConfig cfg{};
    omok::WinChecker win(cfg);
    omok::RenjuRuleChecker renju(cfg);
    omok::VcfSearcher vcf(win, renju);

    // Black has a 4-3 winning spot at (7,7), BUT White ALREADY has a live 4 threatening (2,8)!
    // Black CANNOT ignore White's 4 with a non-winning 4 -> Attack VCF must return false!
    omok::Board b;
    b.makeMove({7, 3}, omok::Stone::White);
    b.makeMove({7, 4}, omok::Stone::Black);
    b.makeMove({7, 5}, omok::Stone::Black);
    b.makeMove({7, 6}, omok::Stone::Black);
    b.makeMove({5, 7}, omok::Stone::Black);
    b.makeMove({6, 7}, omok::Stone::Black);

    b.makeMove({2, 4}, omok::Stone::White);
    b.makeMove({2, 5}, omok::Stone::White);
    b.makeMove({2, 6}, omok::Stone::White);
    b.makeMove({2, 7}, omok::Stone::White);
    b.makeMove({2, 3}, omok::Stone::Black);

    omok::VcfLimits limits{};
    limits.maxPlies = 16;
    limits.deadline = omok::Clock::now() + std::chrono::milliseconds(200);
    const auto res = vcf.findWinningVcf(b, omok::Stone::Black, limits);
    EXPECT(!res.found);
}

void testFourThreeForksBlackAndWhite() {
    omok::BotConfig cfg{};
    cfg.ttMb = 4;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);

    // 1. Black 4-3 winning fork.
    {
        omok::Board b;
        b.makeMove({7, 3}, omok::Stone::White);
        b.makeMove({7, 4}, omok::Stone::Black);
        b.makeMove({7, 5}, omok::Stone::Black);
        b.makeMove({7, 6}, omok::Stone::Black);
        b.makeMove({5, 7}, omok::Stone::Black);
        b.makeMove({6, 7}, omok::Stone::Black);
        b.makeMove({11, 5}, omok::Stone::White);
        b.makeMove({11, 6}, omok::Stone::White);
        b.makeMove({11, 7}, omok::Stone::White);
        b.makeMove({12, 5}, omok::Stone::White);

        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx());
        EXPECT(res.move == omok::Move{7, 7});
        EXPECT(res.stats.vcf);
        EXPECT(res.stats.score > 900000);
        EXPECT(res.stats.pv.size() == 3U);
    }

    // 2. White 4-3 winning fork.
    {
        omok::Board b;
        b.makeMove({7, 3}, omok::Stone::Black);
        b.makeMove({7, 4}, omok::Stone::White);
        b.makeMove({7, 5}, omok::Stone::White);
        b.makeMove({7, 6}, omok::Stone::White);
        b.makeMove({5, 7}, omok::Stone::White);
        b.makeMove({6, 7}, omok::Stone::White);
        b.makeMove({12, 4}, omok::Stone::Black);
        b.makeMove({12, 5}, omok::Stone::Black);
        b.makeMove({12, 6}, omok::Stone::Black);

        const auto res = strategy->chooseMove(b, omok::Stone::White, makeCtx());
        EXPECT(res.move == omok::Move{7, 7});
        EXPECT(res.stats.vcf);
        EXPECT(res.stats.score > 900000);
        EXPECT(res.stats.pv.size() == 3U);
    }
}

void testMultiStepAttackVcfPuzzles() {
    omok::BotConfig cfg{};
    cfg.ttMb = 4;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);

    // 1. 6-ply Attack VCF (3 attacker moves -> PV length 5).
    {
        const omok::Board b = buildSixPlyBlackVcfBoard();
        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx());
        EXPECT(res.move == omok::Move{7, 7});
        EXPECT(res.stats.vcf);
        EXPECT(res.stats.pv.size() == 5U);
        EXPECT(res.stats.score > 900000);
    }

    // 2. 8-ply Attack VCF (4 attacker moves -> PV length 7).
    {
        const omok::Board b = buildEightPlyBlackVcfBoard();
        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx());
        EXPECT(res.move == omok::Move{7, 7});
        EXPECT(res.stats.vcf);
        EXPECT(res.stats.pv.size() == 7U);
        EXPECT(res.stats.score > 900000);
    }

    // 3. 12-ply Attack VCF (6 attacker moves -> PV length 11).
    {
        const omok::Board b = buildTwelvePlyBlackVcfBoard();
        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx());
        EXPECT(res.move == omok::Move{7, 4});
        EXPECT(res.stats.vcf);
        EXPECT(res.stats.pv.size() == 11U);
        EXPECT(res.stats.score > 900000);
    }
}

void testOpponentVcfDefensePuzzles() {
    omok::BotConfig cfg{};
    cfg.ttMb = 4;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);
    omok::VcfSearcher verifier(win, renju);

    // 1. White detects and refutes Black's incoming 6-ply VCF.
    {
        omok::Board b = buildSixPlyBlackVcfBoard();
        // Remove White's distraction open-3 so White cannot simply win on row 2 first.
        omok::Board clean;
        clean.makeMove({7, 3}, omok::Stone::White);
        clean.makeMove({7, 4}, omok::Stone::Black);
        clean.makeMove({7, 5}, omok::Stone::Black);
        clean.makeMove({7, 6}, omok::Stone::Black);
        clean.makeMove({5, 7}, omok::Stone::White);
        clean.makeMove({6, 7}, omok::Stone::Black);
        clean.makeMove({8, 7}, omok::Stone::Black);
        clean.makeMove({9, 8}, omok::Stone::Black);
        clean.makeMove({9, 9}, omok::Stone::Black);
        clean.makeMove({6, 5}, omok::Stone::White);
        clean.makeMove({10, 9}, omok::Stone::White);
        clean.makeMove({1, 1}, omok::Stone::White);

        omok::VcfLimits verifyLimits{};
        verifyLimits.maxPlies = 18;
        verifyLimits.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
        EXPECT(verifier.findWinningVcf(clean, omok::Stone::Black, verifyLimits).found);

        const auto res = strategy->chooseMove(clean, omok::Stone::White, makeCtx());
        EXPECT(omok::Board::isInBounds(res.move));
        EXPECT(clean.isEmpty(res.move));

        clean.makeMove(res.move, omok::Stone::White);
        verifyLimits.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
        verifier.newTurn();
        const auto afterDef = verifier.findWinningVcf(clean, omok::Stone::Black, verifyLimits);
        EXPECT(!afterDef.found);
    }

    // 2. White detects and refutes Black's incoming 12-ply VCF!
    {
        omok::Board b;
        b.makeMove({7, 0}, omok::Stone::White);
        b.makeMove({7, 1}, omok::Stone::Black);
        b.makeMove({7, 2}, omok::Stone::Black);
        b.makeMove({7, 3}, omok::Stone::Black);
        b.makeMove({5, 4}, omok::Stone::White);
        b.makeMove({6, 4}, omok::Stone::Black);
        b.makeMove({8, 4}, omok::Stone::Black);
        b.makeMove({9, 3}, omok::Stone::White);
        b.makeMove({9, 5}, omok::Stone::Black);
        b.makeMove({9, 6}, omok::Stone::Black);
        b.makeMove({11, 7}, omok::Stone::White);
        b.makeMove({10, 7}, omok::Stone::Black);
        b.makeMove({8, 7}, omok::Stone::Black);
        b.makeMove({7, 6}, omok::Stone::White);
        b.makeMove({7, 8}, omok::Stone::Black);
        b.makeMove({7, 9}, omok::Stone::Black);
        b.makeMove({5, 10}, omok::Stone::Black);
        b.makeMove({6, 10}, omok::Stone::Black);
        b.makeMove({6, 2}, omok::Stone::White);
        b.makeMove({10, 6}, omok::Stone::White);
        b.makeMove({6, 9}, omok::Stone::White);
        b.makeMove({10, 5}, omok::Stone::White);
        b.makeMove({8, 5}, omok::Stone::White);

        omok::VcfLimits verifyLimits{};
        verifyLimits.maxPlies = 18;
        verifyLimits.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
        verifier.newTurn();
        EXPECT(verifier.findWinningVcf(b, omok::Stone::Black, verifyLimits).found);

        const auto res = strategy->chooseMove(b, omok::Stone::White, makeCtx());
        EXPECT(omok::Board::isInBounds(res.move));
        EXPECT(b.isEmpty(res.move));

        b.makeMove(res.move, omok::Stone::White);
        verifyLimits.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
        verifier.newTurn();
        const auto afterDef = verifier.findWinningVcf(b, omok::Stone::Black, verifyLimits);
        EXPECT(!afterDef.found);
    }
}

void testCounterFourDefenseVcfVerification() {
    omok::BotConfig cfg{};
    cfg.ttMb = 4;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);
    omok::VcfSearcher verifier(win, renju);

    static_assert(noexcept(renju.checkForbidden(std::declval<const omok::Board&>(), omok::Move{7, 7},
                                                omok::Stone::Black)));
    static_assert(noexcept(renju.isForbidden(std::declval<const omok::Board&>(), omok::Move{7, 7},
                                             omok::Stone::Black)));

    // 1. Useless counter-four must NOT falsely refute opponent's VCF!
    // Black has a winning 6-ply VCF in rows 7..9.
    // White has an unrelated closed-3 on row 2: B(2,4), W(2,5), W(2,6), W(2,7).
    // W(2,8) creates a single counter-four forcing B(2,9), after which Black STILL wins by VCF!
    {
        omok::Board b;
        // Black 6-ply VCF pattern.
        b.makeMove({7, 3}, omok::Stone::White);
        b.makeMove({7, 4}, omok::Stone::Black);
        b.makeMove({7, 5}, omok::Stone::Black);
        b.makeMove({7, 6}, omok::Stone::Black);
        b.makeMove({5, 7}, omok::Stone::White);
        b.makeMove({6, 7}, omok::Stone::Black);
        b.makeMove({8, 7}, omok::Stone::Black);
        b.makeMove({9, 8}, omok::Stone::Black);
        b.makeMove({9, 9}, omok::Stone::Black);
        b.makeMove({6, 5}, omok::Stone::White);
        b.makeMove({10, 9}, omok::Stone::White);
        b.makeMove({8, 9}, omok::Stone::White);

        // White's unrelated closed-3 -> (2,8) is a useless counter-four with forced reply (2,9).
        b.makeMove({2, 4}, omok::Stone::Black);
        b.makeMove({2, 5}, omok::Stone::White);
        b.makeMove({2, 6}, omok::Stone::White);
        b.makeMove({2, 7}, omok::Stone::White);

        omok::VcfLimits verifyLimits{};
        verifyLimits.maxPlies = 18;
        verifyLimits.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
        verifier.newTurn();
        EXPECT(verifier.findWinningVcf(b, omok::Stone::Black, verifyLimits).found);

        // Confirm W(2,8) really is a counter-four that does NOT stop Black's VCF after B(2,9).
        const omok::MoveThreatInfo cfInfo =
            omok::VcfSearcher::analyzeMoveThreats(b, {2, 8}, omok::Stone::White, false);
        EXPECT(!cfInfo.isImmediateWin);
        EXPECT(cfInfo.threatCount == 1);
        EXPECT(cfInfo.threats[0] == omok::Move{2, 9});
        {
            omok::Board sim = b;
            sim.makeMove({2, 8}, omok::Stone::White);
            sim.makeMove({2, 9}, omok::Stone::Black);
            verifier.newTurn();
            verifyLimits.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
            EXPECT(verifier.findWinningVcf(sim, omok::Stone::Black, verifyLimits).found);
        }

        const auto res = strategy->chooseMove(b, omok::Stone::White, makeCtx());
        EXPECT(omok::Board::isInBounds(res.move));
        EXPECT(b.isEmpty(res.move));
        EXPECT(res.move != omok::Move{2, 8});

        // White's chosen move must genuinely refute Black's VCF.
        b.makeMove(res.move, omok::Stone::White);
        verifier.newTurn();
        verifyLimits.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
        const auto afterDef = verifier.findWinningVcf(b, omok::Stone::Black, verifyLimits);
        EXPECT(!afterDef.found);
    }

    // 2. Suicidal counter-four (forced Black reply creates an immediate Black open-4 win!)
    // must be rejected as a refuter and must NOT short-circuit.
    {
        omok::Board b;
        // Black 6-ply VCF pattern.
        b.makeMove({7, 3}, omok::Stone::White);
        b.makeMove({7, 4}, omok::Stone::Black);
        b.makeMove({7, 5}, omok::Stone::Black);
        b.makeMove({7, 6}, omok::Stone::Black);
        b.makeMove({5, 7}, omok::Stone::White);
        b.makeMove({6, 7}, omok::Stone::Black);
        b.makeMove({8, 7}, omok::Stone::Black);
        b.makeMove({9, 8}, omok::Stone::Black);
        b.makeMove({9, 9}, omok::Stone::Black);
        b.makeMove({6, 5}, omok::Stone::White);
        b.makeMove({10, 9}, omok::Stone::White);
        b.makeMove({8, 9}, omok::Stone::White);

        // White closed-3 at (2,5..7) blocked at (2,4): W(2,8) forces B(2,9),
        // which completes an immediate unstoppable Black open-4 on col 9: B(1,9), [2,9], B(3,9), B(4,9)!
        b.makeMove({2, 4}, omok::Stone::Black);
        b.makeMove({2, 5}, omok::Stone::White);
        b.makeMove({2, 6}, omok::Stone::White);
        b.makeMove({2, 7}, omok::Stone::White);
        b.makeMove({1, 9}, omok::Stone::Black);
        b.makeMove({3, 9}, omok::Stone::Black);
        b.makeMove({4, 9}, omok::Stone::Black);

        omok::VcfLimits verifyLimits{};
        verifyLimits.maxPlies = 18;
        verifyLimits.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
        verifier.newTurn();
        EXPECT(verifier.findWinningVcf(b, omok::Stone::Black, verifyLimits).found);

        const auto res = strategy->chooseMove(b, omok::Stone::White, makeCtx());
        EXPECT(omok::Board::isInBounds(res.move));
        EXPECT(b.isEmpty(res.move));
        EXPECT(res.move != omok::Move{2, 8});

        b.makeMove(res.move, omok::Stone::White);
        verifier.newTurn();
        verifyLimits.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
        const auto afterDef = verifier.findWinningVcf(b, omok::Stone::Black, verifyLimits);
        EXPECT(!afterDef.found);
    }
}

void testWhiteForbiddenPointTrapPuzzles() {
    omok::BotConfig cfg{};
    cfg.ttMb = 4;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);

    // 1. White creates a 4 whose unique Black defense square (7,7) is Black 3-3 forbidden!
    {
        omok::Board b;
        b.makeMove({7, 4}, omok::Stone::Black);  // Blocks left so only (7,9) makes the 4!
        b.makeMove({7, 5}, omok::Stone::White);
        b.makeMove({7, 6}, omok::Stone::White);
        b.makeMove({7, 8}, omok::Stone::White);
        // Black stones making (7,7) a Black 3-3 forbidden square.
        b.makeMove({5, 7}, omok::Stone::Black);
        b.makeMove({6, 7}, omok::Stone::Black);
        b.makeMove({5, 5}, omok::Stone::Black);
        b.makeMove({6, 6}, omok::Stone::Black);
        // Black open-3 distraction elsewhere so White must play the instant trap!
        b.makeMove({12, 5}, omok::Stone::Black);
        b.makeMove({12, 6}, omok::Stone::Black);
        b.makeMove({12, 7}, omok::Stone::Black);

        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleThree);

        const auto res = strategy->chooseMove(b, omok::Stone::White, makeCtx());
        EXPECT(res.move == omok::Move{7, 9});
        EXPECT(res.stats.vcf);
        EXPECT(res.stats.score > 900000);
    }

    // 2. White creates a 4 whose unique Black defense square (7,7) is Black Overline forbidden!
    {
        omok::Board b;
        b.makeMove({7, 4}, omok::Stone::Black);
        b.makeMove({7, 5}, omok::Stone::White);
        b.makeMove({7, 6}, omok::Stone::White);
        b.makeMove({7, 8}, omok::Stone::White);
        // Black stones on Col 7 making (7,7) a 6-in-a-row OVERLINE forbidden square.
        b.makeMove({4, 7}, omok::Stone::Black);
        b.makeMove({5, 7}, omok::Stone::Black);
        b.makeMove({6, 7}, omok::Stone::Black);
        b.makeMove({8, 7}, omok::Stone::Black);
        b.makeMove({9, 7}, omok::Stone::Black);
        // Black open-3 distraction elsewhere.
        b.makeMove({12, 5}, omok::Stone::Black);
        b.makeMove({12, 6}, omok::Stone::Black);
        b.makeMove({12, 7}, omok::Stone::Black);

        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::Overline);

        const auto res = strategy->chooseMove(b, omok::Stone::White, makeCtx());
        EXPECT(res.move == omok::Move{7, 9});
        EXPECT(res.stats.vcf);
        EXPECT(res.stats.score > 900000);
    }
}

void testStrictTimeLimitOnV4() {
    omok::BotConfig cfg{};
    cfg.ttMb = 8;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);

    omok::Board b;
    const std::vector<std::pair<omok::Move, omok::Stone>> stones = {
        {{7, 7}, omok::Stone::Black},  {{7, 8}, omok::Stone::White},
        {{8, 7}, omok::Stone::Black},  {{6, 7}, omok::Stone::White},
        {{8, 8}, omok::Stone::Black},  {{6, 8}, omok::Stone::White},
        {{9, 6}, omok::Stone::Black},  {{6, 6}, omok::Stone::White},
        {{7, 6}, omok::Stone::Black},  {{9, 9}, omok::Stone::White},
        {{5, 8}, omok::Stone::Black},  {{8, 6}, omok::Stone::White},
        {{5, 6}, omok::Stone::Black},  {{9, 7}, omok::Stone::White},
        {{6, 9}, omok::Stone::Black},  {{10, 6}, omok::Stone::White},
        {{4, 7}, omok::Stone::Black},  {{5, 7}, omok::Stone::White},
        {{8, 9}, omok::Stone::Black},  {{7, 5}, omok::Stone::White},
        {{10, 8}, omok::Stone::Black}, {{6, 5}, omok::Stone::White},
        {{5, 9}, omok::Stone::Black},  {{9, 8}, omok::Stone::White},
        {{10, 7}, omok::Stone::Black}, {{4, 8}, omok::Stone::White},
        {{7, 9}, omok::Stone::Black},  {{10, 9}, omok::Stone::White},
    };
    for (const auto& [mv, st] : stones) {
        EXPECT(b.makeMove(mv, st));
    }

    const auto wallStart = omok::Clock::now();
    const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx(300, 180, 29));
    const auto wallMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(omok::Clock::now() - wallStart)
            .count();

    EXPECT(omok::Board::isInBounds(res.move));
    EXPECT(b.isEmpty(res.move));
    EXPECT(!renju.isForbidden(b, res.move, omok::Stone::Black));
    EXPECT(wallMs < 450);
    EXPECT(res.stats.nodes > 0ULL);
    EXPECT(res.stats.candidates > 0);
    EXPECT(!res.stats.pv.empty());
    EXPECT(!res.stats.topMoves.empty());
}

void testR1EngineRegressions() {
    omok::RuleConfig rc{};
    omok::WinChecker win(rc);
    omok::RenjuRuleChecker renju(rc);

    // R1 #6: Legacy VCT failCache must not be polluted by truncated searches (tight node limit).
    {
        omok::VcfSearcher searcher(win, renju);
        omok::Board b;
        // Black open-3 -> proven 1-step VCT win.
        b.makeMove({7, 6}, omok::Stone::Black);
        b.makeMove({0, 0}, omok::Stone::White);
        b.makeMove({7, 7}, omok::Stone::Black);
        b.makeMove({0, 1}, omok::Stone::White);
        b.makeMove({7, 8}, omok::Stone::Black);
        b.makeMove({0, 2}, omok::Stone::White);

        // First call with ultra-tight node cap so search truncates/aborts without proving.
        searcher.newTurn();
        omok::VcfLimits tight{};
        tight.useDfpn = false;
        tight.maxVctDepth = 1;
        tight.maxPlies = 8;
        tight.maxNodes = 2ULL;
        tight.deadline = omok::Clock::now() + std::chrono::milliseconds(500);
        const auto r1 = searcher.findWinningVctInPlace(b, omok::Stone::Black, {}, tight);
        EXPECT(!r1.found);

        // Second call WITHOUT newTurn() and with normal budget must NOT hit a poisoned failCache.
        omok::VcfLimits full{};
        full.useDfpn = false;
        full.maxVctDepth = 1;
        full.maxPlies = 8;
        full.maxNodes = 50000ULL;
        full.deadline = omok::Clock::now() + std::chrono::milliseconds(500);
        const auto r2 = searcher.findWinningVctInPlace(b, omok::Stone::Black, {}, full);
        EXPECT(r2.found);
        EXPECT(r2.firstMove == omok::Move{7, 5} || r2.firstMove == omok::Move{7, 9});
    }

    // R1 #7: df-pn VCT extractPv must preserve original deadline/node limits and still return
    // firstMove even when budget is tight.
    {
        omok::VcfSearcher searcher(win, renju);
        omok::Board b;
        b.makeMove({7, 6}, omok::Stone::Black);
        b.makeMove({0, 0}, omok::Stone::White);
        b.makeMove({7, 7}, omok::Stone::Black);
        b.makeMove({0, 1}, omok::Stone::White);
        b.makeMove({7, 8}, omok::Stone::Black);
        b.makeMove({0, 2}, omok::Stone::White);

        searcher.newTurn();
        omok::VcfLimits lim{};
        lim.useDfpn = true;
        lim.maxVctDepth = 2;
        lim.maxPlies = 10;
        lim.maxNodes = 20000ULL;
        const auto t0 = omok::Clock::now();
        lim.deadline = t0 + std::chrono::milliseconds(200);
        const auto res = searcher.findWinningVctInPlace(b, omok::Stone::Black, {}, lim);
        const auto elapsedMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(omok::Clock::now() - t0).count();
        EXPECT(res.found);
        EXPECT(res.firstMove.isValid() && b.isEmpty(res.firstMove));
        EXPECT(elapsedMs < 250);
    }

    // R1 #8: Multi-pair forced counter-four chain must evaluate opponent VCF on the full
    // post-chain board, not after just 1 pair.
    {
        omok::Board b;
        // Black 2-step VCF: B(2,7) -> W(2,8) -> B(4,7) open-4 on col 7 (0,7..5,7).
        b.makeMove({2, 3}, omok::Stone::White);
        b.makeMove({2, 4}, omok::Stone::Black);
        b.makeMove({2, 5}, omok::Stone::Black);
        b.makeMove({2, 6}, omok::Stone::Black);
        b.makeMove({1, 7}, omok::Stone::Black);
        b.makeMove({3, 7}, omok::Stone::Black);

        // White 2-pair forced counter-four chain:
        //   Pair 1: W(9,11) -> forced B(5,11) [makes Black row-5 four pointing to (5,7)]
        //   -> forced W(5,7) [caps col 7 destroying Black's VCF AND makes White row-5 four]
        //   Pair 2: forced B(5,3) [no Black threats; Black no longer has VCF!].
        b.makeMove({6, 11}, omok::Stone::White);
        b.makeMove({7, 11}, omok::Stone::White);
        b.makeMove({8, 11}, omok::Stone::White);
        b.makeMove({10, 11}, omok::Stone::Black);

        b.makeMove({5, 8}, omok::Stone::Black);
        b.makeMove({5, 9}, omok::Stone::Black);
        b.makeMove({5, 10}, omok::Stone::Black);
        b.makeMove({5, 12}, omok::Stone::White);

        b.makeMove({5, 2}, omok::Stone::Black);
        b.makeMove({5, 4}, omok::Stone::White);
        b.makeMove({5, 5}, omok::Stone::White);
        b.makeMove({5, 6}, omok::Stone::White);
        b.makeMove({4, 8}, omok::Stone::White);  // block incidental diagonal (2,6)-(5,9)
        b.makeMove({3, 5}, omok::Stone::White);  // block incidental diagonal (1,7)-(5,3)
        b.makeMove({3, 6}, omok::Stone::White);  // block incidental diagonal (2,5)-(5,8)

        omok::VcfSearcher verifier(win, renju);
        omok::VcfLimits vlim{};
        vlim.maxPlies = 18;
        vlim.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
        // Verify setup: Black has winning VCF before White moves.
        EXPECT(verifier.findWinningVcf(b, omok::Stone::Black, vlim).found);

        // Verify setup: after only 1 pair (W(9,11), B(5,11)), Black still has an immediate 5 at (5,7).
        {
            omok::Board onePair = b;
            onePair.makeMove({9, 11}, omok::Stone::White);
            onePair.makeMove({5, 11}, omok::Stone::Black);
            omok::Move imm = omok::kInvalidMove;
            EXPECT(verifier.hasImmediateWin(onePair, omok::Stone::Black, imm));
            EXPECT(imm == omok::Move{5, 7});
        }

        // Verify setup: after the full 2-pair chain (W(9,11), B(5,11), W(5,7), B(5,3)), Black has NO VCF.
        {
            omok::Board twoPairs = b;
            twoPairs.makeMove({9, 11}, omok::Stone::White);
            twoPairs.makeMove({5, 11}, omok::Stone::Black);
            twoPairs.makeMove({5, 7}, omok::Stone::White);
            twoPairs.makeMove({5, 3}, omok::Stone::Black);
            verifier.newTurn();
            vlim.deadline = omok::Clock::now() + std::chrono::milliseconds(300);
            EXPECT(!verifier.findWinningVcf(twoPairs, omok::Stone::Black, vlim).found);
        }

        omok::BotConfig cfg{};
        cfg.ttMb = 8;
        omok::EngineDeps deps{win, renju};
        auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);
        auto ctx = makeCtx(600, 350, b.moveCount() + 1);
        ctx.threads = 1;
        const auto res = strategy->chooseMove(b, omok::Stone::White, ctx);
        EXPECT(res.move.isValid() && b.isEmpty(res.move));
    }
}

}  // namespace

int main() {
    testBasicTacticsOnV4();
    testVcfSafetyGuardOpponentHasFour();
    testFourThreeForksBlackAndWhite();
    testMultiStepAttackVcfPuzzles();
    testOpponentVcfDefensePuzzles();
    testCounterFourDefenseVcfVerification();
    testWhiteForbiddenPointTrapPuzzles();
    testStrictTimeLimitOnV4();
    testVcfDefenderBlockMakesFour();
    testVctCounterFourGeneralization();
    testVctWhiteThreeAllDefensesForbidden();
    testMultiStepVct();
    testDfpnVct();
    testVcfCandidateBufferNeverTruncates();
    testR1EngineRegressions();

    std::cout << "test_tactics_advanced: " << gPassed << " passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
