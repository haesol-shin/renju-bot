#include <iostream>
#include <memory>
#include <stdexcept>

#include "omok/board.hpp"
#include "omok/move_generator.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/strategy_factory.hpp"
#include "omok/win_checker.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void check(bool condition, const char* expr, int line) {
    if (condition) {
        ++gPassed;
    } else {
        ++gFailed;
        std::cerr << "[FAIL] test_tactics_basic.cpp:" << line << " -> " << expr << '\n';
    }
}

#define EXPECT(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

omok::SearchContext makeCtx(int turn = 1) {
    omok::SearchContext ctx{};
    ctx.turnStart = omok::Clock::now();
    ctx.hardTimeMs = 1650;
    ctx.softTimeMs = 900;
    ctx.deadline = ctx.turnStart + std::chrono::milliseconds(ctx.hardTimeMs);
    ctx.turnNumber = turn;
    return ctx;
}

void testEmptyBoardCenter() {
    omok::BotConfig cfg{};
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("greedy", deps, cfg);

    omok::Board b;
    const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx(1));
    EXPECT(res.move == omok::Move{7, 7});
    EXPECT(res.stats.candidates == 1);
    EXPECT(res.stats.nodes >= 1);
    EXPECT(!res.stats.pv.empty());
    EXPECT(!res.stats.topMoves.empty());
}

void testImmediateWinBlackAndWhite() {
    omok::BotConfig cfg{};
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("greedy", deps, cfg);

    // 1. Black completes immediate exact 5 (broken 4: B B . B B).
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

        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx(9));
        EXPECT(res.move == omok::Move{7, 7});
    }

    // 2. White completes immediate 6-in-a-row win.
    {
        omok::Board b;
        b.makeMove({5, 3}, omok::Stone::White);
        b.makeMove({5, 4}, omok::Stone::White);
        b.makeMove({5, 5}, omok::Stone::White);
        b.makeMove({5, 7}, omok::Stone::White);
        b.makeMove({5, 8}, omok::Stone::White);
        b.makeMove({10, 10}, omok::Stone::Black);

        const auto res = strategy->chooseMove(b, omok::Stone::White, makeCtx(7));
        EXPECT(res.move == omok::Move{5, 6});
    }
}

void testDefendOpponentFour() {
    omok::BotConfig cfg{};
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("greedy", deps, cfg);

    // White threatens broken 4 at (7, 7); Black must block (7, 7).
    omok::Board b;
    b.makeMove({7, 5}, omok::Stone::White);
    b.makeMove({7, 6}, omok::Stone::White);
    b.makeMove({7, 8}, omok::Stone::White);
    b.makeMove({7, 9}, omok::Stone::White);
    b.makeMove({3, 3}, omok::Stone::Black);
    b.makeMove({3, 4}, omok::Stone::Black);
    b.makeMove({3, 5}, omok::Stone::Black);

    const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx(8));
    EXPECT(res.move == omok::Move{7, 7});
}

void testDefenseSquareIsBlackForbiddenFallbackNoCrash() {
    omok::BotConfig cfg{};
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("greedy", deps, cfg);

    // White has a broken 4 whose ONLY winning point is (7, 7): W(7,5), W(7,6), W(7,8), W(7,9).
    // Wait: if Black puts stones on vertical (5,7),(6,7) and main diag (5,5),(6,6),
    // then (7,7) is a Black 3-3 forbidden move!
    omok::Board b;
    b.makeMove({7, 5}, omok::Stone::White);
    b.makeMove({7, 6}, omok::Stone::White);
    b.makeMove({7, 8}, omok::Stone::White);
    b.makeMove({7, 9}, omok::Stone::White);
    b.makeMove({5, 7}, omok::Stone::Black);
    b.makeMove({6, 7}, omok::Stone::Black);
    b.makeMove({5, 5}, omok::Stone::Black);
    b.makeMove({6, 6}, omok::Stone::Black);

    EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::DoubleThree);

    // Must NOT crash, must NOT play forbidden (7,7), must return a valid legal move.
    const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx(9));
    EXPECT(omok::Board::isInBounds(res.move));
    EXPECT(b.isEmpty(res.move));
    EXPECT(res.move != omok::Move{7, 7});
    EXPECT(!renju.isForbidden(b, res.move, omok::Stone::Black));
}

void testBlackAvoidsForbiddenMove() {
    omok::BotConfig cfg{};
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create("greedy", deps, cfg);

    // (7,7) is a tempting 4-4 spot for Black, but it is forbidden!
    omok::Board b;
    b.makeMove({7, 4}, omok::Stone::Black);
    b.makeMove({7, 5}, omok::Stone::Black);
    b.makeMove({7, 6}, omok::Stone::Black);
    b.makeMove({4, 7}, omok::Stone::Black);
    b.makeMove({5, 7}, omok::Stone::Black);
    b.makeMove({6, 7}, omok::Stone::Black);
    b.makeMove({0, 0}, omok::Stone::White);

    EXPECT(renju.checkForbidden(b, {7, 7}, omok::Stone::Black) == omok::ForbiddenType::DoubleFour);

    const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx(8));
    EXPECT(omok::Board::isInBounds(res.move));
    EXPECT(b.isEmpty(res.move));
    EXPECT(!renju.isForbidden(b, res.move, omok::Stone::Black));
}

void testFactoryUnknownStrategyThrows() {
    omok::BotConfig cfg{};
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};

    bool threw = false;
    try {
        auto s = omok::StrategyFactory::create("nonexistent_algo", deps, cfg);
        (void)s;
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    EXPECT(threw);
}

}  // namespace

int main() {
    testEmptyBoardCenter();
    testImmediateWinBlackAndWhite();
    testDefendOpponentFour();
    testDefenseSquareIsBlackForbiddenFallbackNoCrash();
    testBlackAvoidsForbiddenMove();
    testFactoryUnknownStrategyThrows();

    std::cout << "test_tactics_basic: " << gPassed << " passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
