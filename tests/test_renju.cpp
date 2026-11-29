#include <iostream>
#include <string>

#include "omok/board.hpp"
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
        std::cerr << "[FAIL] test_renju.cpp:" << line << " -> " << expr << '\n';
    }
}

#define EXPECT(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

void placeStones(omok::Board& b, omok::Stone s, std::initializer_list<omok::Move> moves) {
    for (const omok::Move m : moves) {
        EXPECT(b.makeMove(m, s));
    }
}

void testZobristInvariance() {
    omok::Board b;
    EXPECT(b.zobristHash() == 0);
    EXPECT(b.hashForSide(omok::Stone::Black) != b.hashForSide(omok::Stone::White));

    const auto h0 = b.zobristHash();
    EXPECT(b.makeMove({7, 7}, omok::Stone::Black));
    const auto h1 = b.zobristHash();
    EXPECT(h1 != h0);
    EXPECT(b.makeMove({7, 8}, omok::Stone::White));
    const auto h2 = b.zobristHash();
    EXPECT(h2 != h1);
    EXPECT(b.makeMove({8, 8}, omok::Stone::Black));
    const auto h3 = b.zobristHash();

    EXPECT(b.unmakeMove());
    EXPECT(b.zobristHash() == h2);
    EXPECT(b.unmakeMove());
    EXPECT(b.zobristHash() == h1);
    EXPECT(b.unmakeMove());
    EXPECT(b.zobristHash() == h0);
    EXPECT(b.moveCount() == 0);

    // Transposition invariance: different move order produces identical Zobrist hash.
    omok::Board b2;
    EXPECT(b2.makeMove({8, 8}, omok::Stone::Black));
    EXPECT(b2.makeMove({7, 8}, omok::Stone::White));
    EXPECT(b2.makeMove({7, 7}, omok::Stone::Black));
    EXPECT(b2.zobristHash() == h3);
    EXPECT(b2.hashForSide(omok::Stone::Black) != b2.hashForSide(omok::Stone::White));
}

void testExactFiveAndOverline() {
    omok::WinChecker win;
    omok::RenjuRuleChecker renju;

    // 1. Black exact 5 wins (horizontal).
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 3}, {7, 4}, {7, 5}, {7, 6}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
        EXPECT(win.wouldWin(b, {7, 7}, omok::Stone::Black));
        b.makeMove({7, 7}, omok::Stone::Black);
        EXPECT(win.checkWin(b, {7, 7}, omok::Stone::Black));
    }

    // 2. Black 6-in-a-row is Overline forbidden.
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 2}, {7, 3}, {7, 4}, {7, 6}, {7, 7}});
        EXPECT(renju.checkForbidden(b, {7, 5}, omok::Stone::Black) ==
               omok::ForbiddenType::Overline);
        EXPECT(!win.wouldWin(b, {7, 5}, omok::Stone::Black));
    }

    // 3. Black 7-in-a-row is Overline forbidden.
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 2}, {7, 3}, {7, 4}, {7, 6}, {7, 7}, {7, 8}});
        EXPECT(renju.checkForbidden(b, {7, 5}, omok::Stone::Black) ==
               omok::ForbiddenType::Overline);
    }

    // 4. Exact 5 priority over Overline on another axis!
    {
        omok::Board b;
        // Horizontal exact 5 through (7, 7): (7,5),(7,6),(7,8),(7,9)
        placeStones(b, omok::Stone::Black, {{7, 5}, {7, 6}, {7, 8}, {7, 9}});
        // Vertical 6-in-a-row through (7, 7): (5,7),(6,7),(8,7),(9,7),(10,7)
        placeStones(b, omok::Stone::Black, {{5, 7}, {6, 7}, {8, 7}, {9, 7}, {10, 7}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
        EXPECT(win.wouldWin(b, {7, 7}, omok::Stone::Black));
        b.makeMove({7, 7}, omok::Stone::Black);
        EXPECT(win.checkWin(b, {7, 7}, omok::Stone::Black));
    }

    // 5. Exact 5 priority over 3-3.
    {
        omok::Board b;
        // Horizontal exact 5 through (7,7)
        placeStones(b, omok::Stone::Black, {{7, 3}, {7, 4}, {7, 5}, {7, 6}});
        // Vertical open 3 + diagonal open 3 through (7,7)
        placeStones(b, omok::Stone::Black, {{5, 7}, {6, 7}, {5, 5}, {6, 6}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
        EXPECT(win.wouldWin(b, {7, 7}, omok::Stone::Black));
    }

    // 6. Exact 5 priority over 4-4.
    {
        omok::Board b;
        // Horizontal exact 5 through (7,7)
        placeStones(b, omok::Stone::Black, {{7, 3}, {7, 4}, {7, 5}, {7, 6}});
        // Vertical 4 + diagonal 4 through (7,7)
        placeStones(b, omok::Stone::Black, {{4, 7}, {5, 7}, {6, 7}, {4, 4}, {5, 5}, {6, 6}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
        EXPECT(win.wouldWin(b, {7, 7}, omok::Stone::Black));
    }
}

void testDoubleFour() {
    omok::RenjuRuleChecker renju;

    // 1. Normal Open Four (.BBBB.) MUST be legal (not 4-4!).
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 5}, {7, 6}, {7, 7}});
        EXPECT(renju.checkForbidden(b, {7, 8}, omok::Stone::Black) == omok::ForbiddenType::None);
    }

    // 2. Two-axis 4-4 (horizontal + vertical).
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 4}, {7, 5}, {7, 6}, {4, 7}, {5, 7}, {6, 7}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleFour);
    }

    // 3. 4-3-4 (two fours + one open three -> DoubleFour).
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black,
                    {{7, 4}, {7, 5}, {7, 6}, {4, 7}, {5, 7}, {6, 7}, {8, 8}, {9, 9}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleFour);
    }

    // 4. Same-line double four: B . B [B] B . B
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 3}, {7, 5}, {7, 7}, {7, 9}});
        // Wait: (7,3) . (7,5) (7,6) (7,7) . (7,9) -> placing at (7,6) gives B.BBB.B!
        EXPECT(renju.checkForbidden(b, {7, 6}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleFour);
    }

    // 5. Same-line double four: B B . [B] B . B B
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 2}, {7, 3}, {7, 6}, {7, 8}, {7, 9}});
        // Placing at (7,5): cols 2,3 . 5,6 . 8,9 -> gaps at 4 and 7, dist = 3 != 5 -> DoubleFour!
        EXPECT(renju.checkForbidden(b, {7, 5}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleFour);
    }

    // 6. Same-line double four: B B B . [B] . B B B
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 2}, {7, 3}, {7, 4}, {7, 8}, {7, 9}, {7, 10}});
        // Placing at (7,6): cols 2,3,4 . 6 . 8,9,10 -> gaps at 5 and 7, dist = 2 != 5 -> DoubleFour!
        EXPECT(renju.checkForbidden(b, {7, 6}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleFour);
    }

    // 7. Unrelated 4 on same line NOT containing (r, c) must be ignored!
    {
        omok::Board b;
        // Unrelated horizontal 4 at (7,1)..(7,4), empty at (7,5) and (7,6).
        // Candidate move is (7,7), which also completes a vertical 4: (4,7),(5,7),(6,7).
        placeStones(b, omok::Stone::Black,
                    {{7, 1}, {7, 2}, {7, 3}, {7, 4}, {4, 7}, {5, 7}, {6, 7}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
    }

    // 8. Legal 4-3 (one open four + one open three -> legal).
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 4}, {7, 5}, {7, 6}, {5, 7}, {6, 7}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
    }

    // 9. Four neutralized by overline on both ends: B . B B [B] B . B + another vertical 4 -> legal!
    {
        omok::Board b;
        // Horizontal: (7,2) . (7,4)(7,5)[(7,6)](7,7) . (7,9) -> neither (7,3) nor (7,8) makes exact 5!
        placeStones(b, omok::Stone::Black,
                    {{7, 2}, {7, 4}, {7, 5}, {7, 7}, {7, 9}, {3, 6}, {4, 6}, {5, 6}});
        EXPECT(renju.checkForbidden(b, {7, 6}, omok::Stone::Black) == omok::ForbiddenType::None);
    }
}

void testDoubleThreeAndFalseDoubleThree() {
    omok::RenjuRuleChecker renju;

    // 1. Standard continuous 3-3 (horizontal + vertical).
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 5}, {7, 6}, {5, 7}, {6, 7}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleThree);
    }

    // 2. Continuous 3 + jump (broken) 3 (.BB.B.).
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 5}, {7, 6}, {5, 7}, {8, 7}});
        // Vertical through (7,7): (5,7) . (7,7) (8,7) -> gap at (6,7) makes open 4 (5..8)!
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleThree);
    }

    // 3. Jump 3 + Jump 3.
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 5}, {7, 8}, {5, 7}, {8, 7}});
        // Horizontal: (7,5) . (7,7) (7,8) -> gap at (7,6) makes open 4 (5..8).
        // Vertical: (5,7) . (7,7) (8,7) -> gap at (6,7) makes open 4 (5..8).
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleThree);
    }

    // 4. Single-line ..BBB.. MUST NOT be double-counted as 3-3!
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 6}, {7, 8}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
    }

    // 5. Closed 3 + Open 3 is legal.
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 5}, {7, 6}, {5, 7}, {6, 7}});
        placeStones(b, omok::Stone::White, {{7, 4}});
        // Horizontal W B B B . . -> closed 3; Vertical . . B B B . . -> open 3.
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
    }

    // 6. False 3-3 blocked by overline:
    // Horizontal jump 3 (7,5) . (7,7) (7,8) normally makes open 4 via (7,6),
    // but with Black at (7,3): B . B B B B . -> placing at (7,4) makes 6 (overline), so NOT open 4!
    {
        omok::Board b;
        placeStones(b, omok::Stone::Black, {{7, 3}, {7, 5}, {7, 8}, {5, 7}, {6, 7}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
    }

    // 7. False 3-3 where the only open-4 point `p` is 4-4 forbidden (recursive check)!
    {
        omok::Board b;
        // Horizontal broken 3 through (7,7): (7,5) . (7,7) (7,8). Only open-4 point is p = (7,6).
        // Vertical valid open 3 through (7,7): (5,7), (6,7).
        // Make p = (7,6) a 4-4 by adding a vertical 4 through (7,6): (4,6),(5,6),(6,6).
        // When checking p = (7,6): horizontal has open 4 (7,5..7,8) = 1 four,
        // vertical has (4,6)(5,6)(6,6)(7,6) = 1 four -> p is DoubleFour forbidden!
        // Therefore horizontal is NOT a valid open 3, so (7,7) has only 1 open 3 -> LEGAL!
        placeStones(b, omok::Stone::Black,
                    {{7, 5}, {7, 8}, {5, 7}, {6, 7}, {4, 6}, {5, 6}, {6, 6}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
    }

    // 8. False 3-3 where the only open-4 point `p` is Overline forbidden!
    {
        omok::Board b;
        // Horizontal broken 3 through (7,7): (7,5) . (7,7) (7,8). Only open-4 point is p = (7,6).
        // Vertical valid open 3 through (7,7): (5,7), (6,7).
        // Make p = (7,6) an overline on vertical axis: (4,6),(5,6),(6,6),(8,6),(9,6) -> length 6!
        placeStones(b, omok::Stone::Black,
                    {{7, 5}, {7, 8}, {5, 7}, {6, 7}, {4, 6}, {5, 6}, {6, 6}, {8, 6}, {9, 6}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
    }

    // 9. False 3-3 where the only open-4 point `p` is itself 3-3 forbidden (depth-2 recursion)!
    {
        omok::Board b;
        // Wait: if p = (7,6) makes an open 4 horizontally, it makes 1 four (not 0),
        // and to be 3-3 forbidden at p, p must make 2 open threes on OTHER axes (vertical & diag)!
        // Let's verify: at p = (7,6), horizontal has 1 open four (1 four, 0 open threes).
        // Vertical through (7,6): (5,6),(6,6) -> open three!
        // Main diag through (7,6): (5,4),(6,5) -> open three!
        // Neither interferes with (7,7)'s vertical open 3 ((5,7),(6,7))? Wait: (5,6),(6,6) are next to (5,7),(6,7)
        // which doesn't affect vertical column 7, nor does it create a 4 at (7,7)!
        // Let's double check (7,7) diagonal: (6,6) is on main diag of (7,7) -> (6,6),(7,7) only length 2.
        // Anti-diag of (7,7): (6,8),(8,6) empty.
        // At p=(7,6):
        //   - horizontal: (7,5)(7,6)(7,7)(7,8) -> 1 open four
        //   - vertical: (5,6)(6,6)(7,6) -> 1 open three
        //   - main diag: (5,4)(6,5)(7,6) -> 1 open three
        //   - anti-diag: (6,7)(7,6) -> length 2
        // So p=(7,6) is DoubleThree forbidden!
        // Therefore horizontal is NOT a valid open 3 at (7,7) -> (7,7) is LEGAL!
        placeStones(b, omok::Stone::Black,
                    {{7, 5}, {7, 8}, {5, 7}, {6, 7}, {5, 6}, {6, 6}, {5, 4}, {6, 5}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::None);
    }

    // 10. Partial false 3: continuous ..BBB.. where ONE end p1 is forbidden,
    //     but the OTHER end p2 is legal -> STILL a valid open 3 -> 3-3 FORBIDDEN!
    {
        omok::Board b;
        // Horizontal continuous 3 through (7,7): (7,6),(7,7),(7,8).
        // Two open-4 candidate points: p1 = (7,5) and p2 = (7,9).
        // Vertical valid open 3 through (7,7): (5,7),(6,7).
        // Make p1 = (7,5) DoubleFour forbidden by placing vertical 4 at (4,5),(5,5),(6,5).
        // p2 = (7,9) remains completely legal!
        // Therefore horizontal STILL has a valid open 3 -> (7,7) MUST be DoubleThree!
        placeStones(b, omok::Stone::Black,
                    {{7, 6}, {7, 8}, {5, 7}, {6, 7}, {4, 5}, {5, 5}, {6, 5}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) ==
               omok::ForbiddenType::DoubleThree);
    }
}

void testWhiteNoForbiddenAndOverlineWin() {
    omok::WinChecker win;
    omok::RenjuRuleChecker renju;

    // White 3-3 legal.
    {
        omok::Board b;
        placeStones(b, omok::Stone::White, {{7, 5}, {7, 6}, {5, 7}, {6, 7}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::White) == omok::ForbiddenType::None);
    }

    // White 4-4 legal.
    {
        omok::Board b;
        placeStones(b, omok::Stone::White, {{7, 4}, {7, 5}, {7, 6}, {4, 7}, {5, 7}, {6, 7}});
        EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::White) == omok::ForbiddenType::None);
    }

    // White 6-in-a-row legal & wins!
    {
        omok::Board b;
        placeStones(b, omok::Stone::White, {{7, 2}, {7, 3}, {7, 4}, {7, 6}, {7, 7}});
        EXPECT(renju.checkForbidden(b, {7, 5}, omok::Stone::White) == omok::ForbiddenType::None);
        EXPECT(win.wouldWin(b, {7, 5}, omok::Stone::White));
        b.makeMove({7, 5}, omok::Stone::White);
        EXPECT(win.checkWin(b, {7, 5}, omok::Stone::White));
    }

    // White 7-in-a-row legal & wins!
    {
        omok::Board b;
        placeStones(b, omok::Stone::White, {{7, 2}, {7, 3}, {7, 4}, {7, 6}, {7, 7}, {7, 8}});
        EXPECT(renju.checkForbidden(b, {7, 5}, omok::Stone::White) == omok::ForbiddenType::None);
        EXPECT(win.wouldWin(b, {7, 5}, omok::Stone::White));
        b.makeMove({7, 5}, omok::Stone::White);
        EXPECT(win.checkWin(b, {7, 5}, omok::Stone::White));
    }
}

void testBoardImmutability() {
    omok::RenjuRuleChecker renju;
    omok::Board b;
    placeStones(b, omok::Stone::Black, {{7, 5}, {7, 6}, {5, 7}, {6, 7}});
    const auto hashBefore = b.zobristHash();
    const int countBefore = b.moveCount();

    EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::DoubleThree);
    EXPECT(b.zobristHash() == hashBefore);
    EXPECT(b.moveCount() == countBefore);
    EXPECT(b.isEmpty(7, 7));
}

}  // namespace

int main() {
    testZobristInvariance();
    testExactFiveAndOverline();
    testDoubleFour();
    testDoubleThreeAndFalseDoubleThree();
    testWhiteNoForbiddenAndOverlineWin();
    testBoardImmutability();

    std::cout << "test_renju: " << gPassed << " passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
