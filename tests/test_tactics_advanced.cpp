#include <chrono>
#include <iostream>
#include <memory>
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

    std::cout << "test_tactics_advanced: " << gPassed << " passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
