#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#include "omok/alphabeta_strategy.hpp"
#include "omok/board.hpp"
#include "omok/id_tt_strategy.hpp"
#include "omok/incremental_evaluator.hpp"
#include "omok/pattern_evaluator.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/strategy_factory.hpp"
#include "omok/transposition_table.hpp"
#include "omok/vcf_strategy.hpp"
#include "omok/win_checker.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void check(bool condition, const char* expr, int line) {
    if (condition) {
        ++gPassed;
    } else {
        ++gFailed;
        std::cerr << "[FAIL] test_search.cpp:" << line << " -> " << expr << '\n';
    }
}

#define EXPECT(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

omok::SearchContext makeCtx(int hardMs = 1650, int softMs = 900, int turn = 10) {
    omok::SearchContext ctx{};
    ctx.turnStart = omok::Clock::now();
    ctx.hardTimeMs = hardMs;
    ctx.softTimeMs = softMs;
    ctx.softDeadline = ctx.turnStart + std::chrono::milliseconds(softMs);
    ctx.deadline = ctx.turnStart + std::chrono::milliseconds(hardMs);
    ctx.turnNumber = turn;
    return ctx;
}

void testTranspositionTableBasics() {
    // 1. Default 32MB allocation -> power of two, 16B entries.
    {
        omok::TranspositionTable ttDefault(32U);
        EXPECT(sizeof(omok::TTEntry) == 16U);
        EXPECT(ttDefault.entryCount() == (1ULL << 21U));
        EXPECT(ttDefault.bytesAllocated() == 32ULL * 1024ULL * 1024ULL);
        EXPECT(ttDefault.hitRate() == 0.0);
    }

    // 2. Exact, Lower, Upper bound lookup semantics (small 1MB table for fast tests).
    {
        omok::TranspositionTable tt(1U);
        const std::uint64_t key1 = 0x123456789ABCDEF0ULL;
        const omok::Move mv{7, 7};

        int outScore = 0;
        omok::Move outMove = omok::kInvalidMove;
        EXPECT(!tt.probe(key1, 4, -1000, 1000, 0, outScore, outMove));
        EXPECT(outMove == omok::kInvalidMove);

        // Exact bound at depth 5.
        tt.store(key1, 420, 5, omok::TTBound::Exact, mv, 0);
        EXPECT(tt.probe(key1, 5, -1000, 1000, 0, outScore, outMove));
        EXPECT(outScore == 420);
        EXPECT(outMove == mv);

        // Insufficient depth -> no cutoff, but bestMove is still returned for move ordering!
        outScore = -999;
        outMove = omok::kInvalidMove;
        EXPECT(!tt.probe(key1, 6, -1000, 1000, 0, outScore, outMove));
        EXPECT(outMove == mv);

        // Lower bound (beta cutoff): triggers only when ttScore >= beta.
        const std::uint64_t key2 = 0x0FEDCBA987654321ULL;
        tt.store(key2, 500, 4, omok::TTBound::Lower, omok::Move{6, 6}, 0);
        EXPECT(tt.probe(key2, 4, 100, 500, 0, outScore, outMove));
        EXPECT(outScore == 500);
        EXPECT(outMove == omok::Move{6, 6});
        EXPECT(!tt.probe(key2, 4, 100, 600, 0, outScore, outMove));
        EXPECT(outMove == omok::Move{6, 6});

        // Upper bound (alpha fail-low): triggers only when ttScore <= alpha.
        const std::uint64_t key3 = 0xAABBCCDDEEFF0011ULL;
        tt.store(key3, -300, 4, omok::TTBound::Upper, omok::Move{8, 8}, 0);
        EXPECT(tt.probe(key3, 4, -300, 500, 0, outScore, outMove));
        EXPECT(outScore == -300);
        EXPECT(!tt.probe(key3, 4, -400, 500, 0, outScore, outMove));
        EXPECT(tt.probes() > 0ULL);
        EXPECT(tt.hits() > 0ULL);
        EXPECT(tt.hitRate() > 0.0 && tt.hitRate() <= 1.0);
    }

    // 3. Generation overwrite policy.
    {
        omok::TranspositionTable tt(1U);
        const std::uint64_t bucketStride = static_cast<std::uint64_t>(tt.entryCount() / 4U);
        const std::uint64_t baseKey = 0x1000000000000055ULL;
        // Fill all 4 ways of the same 64B bucket with depth-8 entries.
        for (std::uint64_t w = 0; w < 4U; ++w) {
            tt.store(baseKey + w * bucketStride, 777 + static_cast<int>(w), 8,
                     omok::TTBound::Exact, omok::Move{7, static_cast<int>(w)}, 0);
        }
        const std::uint64_t collidingKey = baseKey + 4ULL * bucketStride;

        // Same generation: shallower 5th colliding key in full bucket replaces lowest-depth slot,
        // wait: verify all 4 stored entries were co-resident before 5th insert, and after
        // advancing generation the old-generation entry IS overwritten by a shallower key.
        int outScore = 0;
        omok::Move outMove = omok::kInvalidMove;
        EXPECT(tt.probe(baseKey, 8, -1000, 1000, 0, outScore, outMove));
        EXPECT(outScore == 777);

        // Advance generation: old-generation entry SHOULD be overwritten even by shallower entry.
        tt.newGeneration();
        tt.store(collidingKey, 111, 2, omok::TTBound::Exact, omok::Move{2, 2}, 0);
        EXPECT(!tt.probe(baseKey, 2, -1000, 1000, 0, outScore, outMove));
        EXPECT(tt.probe(collidingKey, 2, -1000, 1000, 0, outScore, outMove));
        EXPECT(outScore == 111);
        EXPECT(outMove == omok::Move{2, 2});
    }

    // 4. Mate score ply normalization.
    {
        omok::TranspositionTable tt(1U);
        const std::uint64_t winKey = 0x55555555AAAA0001ULL;
        const std::uint64_t loseKey = 0x55555555AAAA0002ULL;

        // Win at ply 5 discovered from ply 4 -> score = kMateScore - 5 = 999995.
        const int winAtPly4 = omok::TranspositionTable::kMateScore - 5;
        tt.store(winKey, winAtPly4, 4, omok::TTBound::Exact, omok::Move{7, 8}, 4);

        // Retrieved at ply 2 -> win in 1 ply from ply 2 = kMateScore - 3 = 999997!
        int outScore = 0;
        omok::Move outMove = omok::kInvalidMove;
        EXPECT(tt.probe(winKey, 4, -2000000, 2000000, 2, outScore, outMove));
        EXPECT(outScore == omok::TranspositionTable::kMateScore - 3);

        // Loss at ply 6 discovered from ply 4 -> score = -(kMateScore - 6).
        const int loseAtPly4 = -(omok::TranspositionTable::kMateScore - 6);
        tt.store(loseKey, loseAtPly4, 4, omok::TTBound::Exact, omok::Move{3, 3}, 4);

        // Retrieved at ply 1 -> loss in 2 plies from ply 1 = -(kMateScore - 3).
        EXPECT(tt.probe(loseKey, 4, -2000000, 2000000, 1, outScore, outMove));
        EXPECT(outScore == -(omok::TranspositionTable::kMateScore - 3));
    }
}

void testIncrementalEvaluatorInvariance() {
    const omok::RuleConfig cfg{};
    omok::PatternEvaluator fullEval(cfg);
    omok::IncrementalPatternEvaluator incEval(cfg);
    omok::IncrementalPatternEvaluator refIncEval(cfg);

    omok::Board board;
    incEval.reset(board);

    EXPECT(incEval.evaluateCurrent(omok::Stone::Black) ==
           fullEval.evaluate(board, omok::Stone::Black));
    EXPECT(incEval.evaluateCurrent(omok::Stone::White) ==
           fullEval.evaluate(board, omok::Stone::White));

    std::mt19937 rng(20261129U);
    omok::Stone side = omok::Stone::Black;

    // 260 random makeMove / unmakeMove steps across the entire 15x15 board (edges, corners, center).
    for (int step = 0; step < 260; ++step) {
        const bool shouldUnmake =
            (board.moveCount() > 0) && ((board.moveCount() >= 45) || ((rng() % 3U) == 0U));

        if (shouldUnmake) {
            const omok::MoveRecord last = board.history().back();
            EXPECT(board.unmakeMove());
            incEval.onUnmakeMove(board, last.move, last.stone);
            side = last.stone;
        } else {
            // Pick a random empty cell (bias 60% toward center/midboard, 40% anywhere including corners).
            omok::Move m{-1, -1};
            for (int tries = 0; tries < 64; ++tries) {
                int r = 0;
                int c = 0;
                if ((rng() % 5U) < 3U) {
                    r = 4 + static_cast<int>(rng() % 7U);
                    c = 4 + static_cast<int>(rng() % 7U);
                } else {
                    r = static_cast<int>(rng() % omok::kBoardSize);
                    c = static_cast<int>(rng() % omok::kBoardSize);
                }
                if (board.isEmpty(r, c)) {
                    m = omok::Move{r, c};
                    break;
                }
            }
            if (!m.isValid()) {
                continue;
            }
            EXPECT(board.makeMove(m, side));
            incEval.onMakeMove(board, m, side);
            side = omok::opposite(side);
        }

        refIncEval.reset(board);
        const int incB = incEval.evaluateCurrent(omok::Stone::Black);
        const int incW = incEval.evaluateCurrent(omok::Stone::White);
        const int refB = refIncEval.evaluateCurrent(omok::Stone::Black);
        const int refW = refIncEval.evaluateCurrent(omok::Stone::White);
        const int fullB = fullEval.evaluate(board, omok::Stone::Black);
        const int fullW = fullEval.evaluate(board, omok::Stone::White);

        EXPECT(incB == refB);
        EXPECT(incW == refW);
        EXPECT(incB == fullB);
        EXPECT(incW == fullW);
    }

    // Unwind all remaining moves back to empty board and verify zero drift.
    while (board.moveCount() > 0) {
        const omok::MoveRecord last = board.history().back();
        EXPECT(board.unmakeMove());
        incEval.onUnmakeMove(board, last.move, last.stone);
    }
    EXPECT(incEval.evaluateCurrent(omok::Stone::Black) == 0);
    EXPECT(incEval.evaluateCurrent(omok::Stone::White) == 0);
}

void testBasicTacticsForStrategy(const std::string& strategyName) {
    omok::BotConfig cfg{};
    cfg.ttMb = 4;  // Fast allocation for unit tests.
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};
    auto strategy = omok::StrategyFactory::create(strategyName, deps, cfg);

    // 1. Immediate Black exact 5 win.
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
        EXPECT(!res.stats.pv.empty());
        EXPECT(!res.stats.topMoves.empty());
    }

    // 2. Defend opponent 4.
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

    // 3. Defense square is Black 3-3 forbidden -> must NOT crash or play (7,7).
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

    // 4. Avoid tempting Black 4-4 forbidden spot.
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

    // 5. 4-3 winning fork detection in 3-ply search!
    // Row 7: W(7,3), B(7,4), B(7,5), B(7,6) -> (7,7) creates a closed-4 threatening (7,8).
    // Col 7: B(5,7), B(6,7) with (3,7),(4,7),(8,7),(9,7) empty -> (7,7) also creates an open-3.
    // 4-3 is legal for Black and forces an unstoppable win!
    {
        omok::Board b;
        b.makeMove({7, 3}, omok::Stone::White);
        b.makeMove({7, 4}, omok::Stone::Black);
        b.makeMove({7, 5}, omok::Stone::Black);
        b.makeMove({7, 6}, omok::Stone::Black);
        b.makeMove({5, 7}, omok::Stone::Black);
        b.makeMove({6, 7}, omok::Stone::Black);
        // White has a dangerous open-3 elsewhere so Black MUST win by forcing 4-3 right now!
        b.makeMove({11, 5}, omok::Stone::White);
        b.makeMove({11, 6}, omok::Stone::White);
        b.makeMove({11, 7}, omok::Stone::White);
        b.makeMove({12, 5}, omok::Stone::White);

        EXPECT(!renju.isForbidden(b, {7, 7}, omok::Stone::Black));

        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx(1650, 900, 11));
        EXPECT(res.move == omok::Move{7, 7});
        EXPECT(res.stats.score > 100000);
    }
}

void testStrictTimeLimitCompliance() {
    omok::BotConfig cfg{};
    cfg.ttMb = 8;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};

    // Crowded tactical midgame board with 28 stones and no immediate 5/4 win.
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

    for (const char* name : {"alphabeta", "id_tt"}) {
        auto strategy = omok::StrategyFactory::create(name, deps, cfg);
        const auto wallStart = omok::Clock::now();
        const auto res = strategy->chooseMove(b, omok::Stone::Black, makeCtx(300, 180, 29));
        const auto wallMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                omok::Clock::now() - wallStart)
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
}

void testLockFreeTranspositionTableConcurrency() {
    omok::TranspositionTable tt(1U);
    constexpr int kNumThreads = 4;
    constexpr int kOpsPerThread = 25000;
    constexpr std::uint64_t kKeyPool = 256ULL;

    std::atomic<int> corruptCount{0};
    std::atomic<std::uint64_t> totalProbes{0ULL};
    std::atomic<std::uint64_t> totalHits{0ULL};

    auto expectedKey = [](std::uint64_t idx) noexcept -> std::uint64_t {
        return 0x9E3779B97F4A7C15ULL * (idx + 1ULL) ^ 0xBF58476D1CE4E5B9ULL;
    };
    auto expectedScore = [](std::uint64_t idx) noexcept -> int {
        return static_cast<int>((idx * 37ULL) % 1000ULL) - 500;
    };
    auto expectedMove = [](std::uint64_t idx) noexcept -> omok::Move {
        return omok::Move{static_cast<int>(idx % 15ULL), static_cast<int>((idx / 15ULL) % 15ULL)};
    };

    std::vector<std::thread> workers;
    workers.reserve(kNumThreads);
    for (int t = 0; t < kNumThreads; ++t) {
        workers.emplace_back([&, t]() {
            std::mt19937_64 rng(0x12345678ULL + static_cast<std::uint64_t>(t) * 997ULL);
            std::uint64_t localProbes = 0ULL;
            std::uint64_t localHits = 0ULL;
            for (int i = 0; i < kOpsPerThread; ++i) {
                const std::uint64_t idx = rng() % kKeyPool;
                const std::uint64_t key = expectedKey(idx);
                const int score = expectedScore(idx);
                const omok::Move mv = expectedMove(idx);

                if ((i & 1) == 0) {
                    tt.store(key, score, 6, omok::TTBound::Exact, mv, 0);
                } else {
                    int outScore = 0;
                    omok::Move outMove = omok::kInvalidMove;
                    if (tt.probe(key, 6, -10000, 10000, 0, outScore, outMove, localProbes,
                                 localHits)) {
                        if (outScore != score || outMove != mv) {
                            corruptCount.fetch_add(1, std::memory_order_relaxed);
                        }
                    } else if (outMove.isValid() && outMove != mv) {
                        corruptCount.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
            totalProbes.fetch_add(localProbes, std::memory_order_relaxed);
            totalHits.fetch_add(localHits, std::memory_order_relaxed);
        });
    }
    for (std::thread& th : workers) {
        th.join();
    }

    tt.addStats(totalProbes.load(), totalHits.load());
    EXPECT(corruptCount.load() == 0);
    EXPECT(tt.probes() == totalProbes.load());
    EXPECT(tt.hits() > 0ULL);
    EXPECT(tt.hitRate() > 0.0 && tt.hitRate() <= 1.0);
}

void testLazySmpVcfSearch() {
    omok::BotConfig cfg{};
    cfg.ttMb = 8;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};

    // Crowded tactical midgame board (same 28-stone testbed).
    omok::Board baseBoard;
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
        EXPECT(baseBoard.makeMove(mv, st));
    }

    // Compare single-threaded (1) and Lazy SMP (4) on the same board: legality + hard time bound.
    for (const int threads : {1, 4}) {
        auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);
        omok::SearchContext ctx = makeCtx(350, 200, 29);
        ctx.threads = threads;
        const auto t0 = omok::Clock::now();
        const auto res = strategy->chooseMove(baseBoard, omok::Stone::Black, ctx);
        const auto wallMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(omok::Clock::now() - t0).count();

        EXPECT(omok::Board::isInBounds(res.move));
        EXPECT(baseBoard.isEmpty(res.move));
        EXPECT(!renju.isForbidden(baseBoard, res.move, omok::Stone::Black));
        EXPECT(wallMs < 500);
        EXPECT(res.stats.nodes > 0ULL);
        EXPECT(res.stats.depth >= 1);
        EXPECT(!res.stats.pv.empty());
        EXPECT(!res.stats.topMoves.empty());
    }

    // Multi-turn pool reuse on one VcfSearchStrategy instance (zero crash/deadlock across turns).
    {
        auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);
        omok::Board b = baseBoard;
        omok::Stone side = omok::Stone::Black;
        for (int ply = 0; ply < 4; ++ply) {
            omok::SearchContext ctx = makeCtx(250, 140, 29 + ply);
            ctx.threads = 4;
            const auto t0 = omok::Clock::now();
            const auto res = strategy->chooseMove(b, side, ctx);
            const auto wallMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(omok::Clock::now() - t0)
                    .count();
            EXPECT(omok::Board::isInBounds(res.move));
            EXPECT(b.isEmpty(res.move));
            EXPECT(!renju.isForbidden(b, res.move, side));
            EXPECT(wallMs < 400);
            EXPECT(b.makeMove(res.move, side));
            if (win.checkWin(b, res.move, side)) {
                break;
            }
            side = omok::opposite(side);
        }
    }
}

void testPonderLifecycle() {
    omok::RuleConfig rules{};
    omok::WinChecker win(rules);
    omok::RenjuRuleChecker renju(rules);
    omok::Board board;
    EXPECT(board.makeMove({7, 7}, omok::Stone::Black));
    EXPECT(board.makeMove({7, 8}, omok::Stone::White));
    EXPECT(board.makeMove({8, 7}, omok::Stone::Black));
    const omok::Move reply{6, 7};
    omok::VcfSearchStrategy strategy(win, renju,
        std::make_unique<omok::IncrementalPatternEvaluator>(rules), 4, 4);
    auto ctx = makeCtx(150, 80, 5);
    ctx.threads = 1;
    ctx.enableBook = false;
    ctx.enableVcf = false;
    const std::uint8_t genBeforePonder = strategy.transpositionTable().generation();
    strategy.startPonder(board, omok::Stone::White, reply, ctx);
    const std::uint8_t genDuringPonder = strategy.transpositionTable().generation();
    EXPECT(genDuringPonder == static_cast<std::uint8_t>((genBeforePonder + 1U) & 0x3FU));
    omok::Board predicted = board;
    EXPECT(predicted.makeMove(reply, omok::Stone::White));
    int cachedScore = 0;
    omok::Move cachedMove = omok::kInvalidMove;
    std::uint64_t probes = 0, hits = 0;
    bool cached = false;
    const auto waitUntil = omok::Clock::now() + std::chrono::milliseconds(500);
    do {
        cached = strategy.transpositionTable().probe(predicted.hashForSide(omok::Stone::Black),
            1, -1000001, 1000001, 0, cachedScore, cachedMove, probes, hits);
        if (!cached) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    } while (!cached && omok::Clock::now() < waitUntil);
    const auto hit = strategy.stopPonder(reply);
    EXPECT(hit.predicted == reply);
    EXPECT(hit.hit);
    EXPECT(cached);
    EXPECT(predicted.isEmpty(cachedMove));
    EXPECT(hit.depth >= 1);
    EXPECT(board.moveCount() == 3);
    EXPECT(board.isEmpty(reply));
    EXPECT(board.makeMove(reply, omok::Stone::White));
    ctx = makeCtx(150, 80, 5);
    ctx.threads = 1;
    ctx.enableBook = false;
    ctx.enableVcf = false;
    const auto result = strategy.chooseMove(board, omok::Stone::Black, ctx);
    // chooseMove must reuse the generation already advanced by startPonder (no double increment).
    EXPECT(strategy.transpositionTable().generation() == genDuringPonder);
    EXPECT(board.isEmpty(result.move));
    EXPECT(!renju.isForbidden(board, result.move, omok::Stone::Black));
    // A subsequent chooseMove without an intervening ponder must advance generation once.
    const auto result2 = strategy.chooseMove(board, omok::Stone::Black, ctx);
    EXPECT(strategy.transpositionTable().generation() ==
           static_cast<std::uint8_t>((genDuringPonder + 1U) & 0x3FU));
    EXPECT(board.isEmpty(result2.move));

    const std::uint8_t genBeforeMultiPonder = strategy.transpositionTable().generation();
    strategy.startPonder(board, omok::Stone::Black, {8, 8}, ctx);
    const auto miss = strategy.stopPonder({9, 9});
    EXPECT(!miss.hit);
    // Immediate cancellation, restart, and destruction while a job is active.
    strategy.startPonder(board, omok::Stone::Black, {8, 8}, ctx);
    strategy.stopPonder();
    strategy.startPonder(board, omok::Stone::Black, {8, 8}, ctx);
    EXPECT(strategy.transpositionTable().generation() ==
           static_cast<std::uint8_t>((genBeforeMultiPonder + 1U) & 0x3FU));
}

void testFactoryRegistrations() {
    omok::BotConfig cfg{};
    cfg.ttMb = 4;
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};

    auto g = omok::StrategyFactory::create("greedy", deps, cfg);
    auto ab = omok::StrategyFactory::create("alphabeta", deps, cfg);
    auto id = omok::StrategyFactory::create("id_tt", deps, cfg);
    auto vcf = omok::StrategyFactory::create("vcf", deps, cfg);
    auto best = omok::StrategyFactory::create("best", deps, cfg);

    EXPECT(g->name() == "greedy");
    EXPECT(ab->name() == "alphabeta");
    EXPECT(id->name() == "id_tt");
    EXPECT(vcf->name() == "vcf");
    EXPECT(best->name() == "vcf");
}

}  // namespace

int main() {
    testTranspositionTableBasics();
    testIncrementalEvaluatorInvariance();
    testBasicTacticsForStrategy("alphabeta");
    testBasicTacticsForStrategy("id_tt");
    testBasicTacticsForStrategy("vcf");
    testStrictTimeLimitCompliance();
    testLockFreeTranspositionTableConcurrency();
    testLazySmpVcfSearch();
    testPonderLifecycle();
    testFactoryRegistrations();

    std::cout << "test_search: " << gPassed << " passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
