#include "omok/id_tt_strategy.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace omok {

namespace {

constexpr int kInfScore = 10000000;
constexpr int kMateScore = TranspositionTable::kMateScore;
constexpr int kMateThreshold = TranspositionTable::kMateThreshold;
constexpr std::uint64_t kTimeCheckMask = 511ULL;  // Check steady_clock every 512 nodes.
constexpr int kHistoryMax = 30000;
constexpr int kTacticalHeuristicThreshold = 3200;

constexpr std::size_t colorIndex(Stone s) noexcept {
    return (s == Stone::Black) ? 0U : 1U;
}

constexpr std::size_t cellIndex(Move m) noexcept {
    return static_cast<std::size_t>(m.r * kBoardSize + m.c);
}

}  // namespace

IterativeDeepeningStrategy::IterativeDeepeningStrategy(
    const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker,
    std::unique_ptr<ISearchEvaluator> evaluator, std::size_t ttSizeMb, int maxDepth)
    : winChecker_(winChecker),
      renjuChecker_(renjuChecker),
      moveGenerator_(winChecker, renjuChecker),
      evaluator_(std::move(evaluator)),
      tt_(ttSizeMb),
      maxDepth_(std::clamp(maxDepth, 1, kMaxIterDepth)) {
    for (auto& arr : history_) {
        arr.fill(0);
    }
    for (auto& k : killers_) {
        k[0] = kInvalidMove;
        k[1] = kInvalidMove;
    }
}

bool IterativeDeepeningStrategy::checkTimeout() noexcept {
    if (timeUp_) {
        return true;
    }
    if ((nodes_ & kTimeCheckMask) == 0ULL) {
        if (Clock::now() >= hardDeadline_) {
            timeUp_ = true;
            return true;
        }
    }
    return false;
}

bool IterativeDeepeningStrategy::isLegalMove(const Board& board, Move m,
                                             Stone sideToMove) const noexcept {
    return m.isValid() && board.isEmpty(m) && !renjuChecker_.isForbidden(board, m, sideToMove);
}

void IterativeDeepeningStrategy::recordKiller(int ply, Move m) noexcept {
    if (ply < 0 || ply >= kMaxPly || !m.isValid()) {
        return;
    }
    auto& slot = killers_[static_cast<std::size_t>(ply)];
    if (slot[0] != m) {
        slot[1] = slot[0];
        slot[0] = m;
    }
}

void IterativeDeepeningStrategy::recordHistory(Stone sideToMove, Move m, int depth) noexcept {
    if (sideToMove == Stone::Empty || !m.isValid()) {
        return;
    }
    int& h = history_[colorIndex(sideToMove)][cellIndex(m)];
    const int bonus = depth * depth * 16;
    h = std::min(h + bonus, kHistoryMax);
}

void IterativeDeepeningStrategy::ageHistory() noexcept {
    for (auto& sideHist : history_) {
        for (int& h : sideHist) {
            h >>= 1;
        }
    }
}

int IterativeDeepeningStrategy::negamax(Board& board, Stone sideToMove, int depth, int alpha,
                                        int beta, int ply, int extensions) {
    const std::size_t p = static_cast<std::size_t>(ply);
    pvLength_[p] = 0;

    ++nodes_;
    if (checkTimeout()) {
        return 0;
    }

    if (board.isFull()) {
        return 0;
    }

    // Mate-distance pruning.
    const int mateUpper = kMateScore - (ply + 1);
    const int mateLower = -(kMateScore - (ply + 2));
    if (alpha >= mateUpper) {
        return alpha;
    }
    if (beta <= mateLower) {
        return beta;
    }

    if (depth <= 0 || ply >= kMaxPly - 1) {
        return evaluator_->evaluateCurrent(sideToMove);
    }

    const bool isPvNode = (beta - alpha > 1);
    const std::uint64_t hashKey = board.hashForSide(sideToMove);

    int ttScore = 0;
    Move ttMove = kInvalidMove;
    if (tt_.probe(hashKey, depth, alpha, beta, ply, ttScore, ttMove)) {
        if (!isPvNode) {
            return ttScore;
        }
    }

    // TT Move Legality Guard: never trust an unverified TT move.
    if (ttMove.isValid() && !isLegalMove(board, ttMove, sideToMove)) {
        ttMove = kInvalidMove;
    }

    auto& moves = moveBuf_[p];
    int count = 0;
    const bool lazyForbidden = (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
    const TacticalStatus status =
        moveGenerator_.generateForSearch(board, sideToMove, moves, count, lazyForbidden);

    if (status == TacticalStatus::ImmediateWin) {
        const Move winMove = moves[0].move;
        pvTable_[p][0] = winMove;
        pvLength_[p] = 1;
        const int winScore = kMateScore - (ply + 1);
        tt_.store(hashKey, winScore, std::max(depth, 1), TTBound::Exact, winMove, ply);
        return winScore;
    }

    if (status == TacticalStatus::OpponentUnstoppable) {
        const int loseScore = -(kMateScore - (ply + 2));
        tt_.store(hashKey, loseScore, std::max(depth, 1), TTBound::Exact, kInvalidMove, ply);
        return loseScore;
    }

    if (count == 0) {
        return 0;
    }

    const int ext =
        (status == TacticalStatus::ForcedDefense && extensions < kMaxExtensions &&
         ply < kMaxPly - 4)
            ? 1
            : 0;

    // Move ordering: TT move -> killers -> history + tactical heuristic score.
    const std::size_t cIdx = colorIndex(sideToMove);
    const Move k0 = killers_[p][0];
    const Move k1 = killers_[p][1];
    bool ttMoveSeen = false;

    std::array<int, kBoardCells> orderScores{};
    for (int i = 0; i < count; ++i) {
        const std::size_t idx = static_cast<std::size_t>(i);
        const Move m = moves[idx].move;
        int ord = moves[idx].score;
        if (ttMove.isValid() && m == ttMove) {
            ord = 10000000;
            ttMoveSeen = true;
        } else {
            if (m == k0) {
                ord += 50000;
            } else if (m == k1) {
                ord += 40000;
            }
            ord += history_[cIdx][cellIndex(m)];
        }
        orderScores[idx] = ord;
    }

    if (ttMove.isValid() && !ttMoveSeen && status == TacticalStatus::Normal &&
        count < kBoardCells) {
        const std::size_t idx = static_cast<std::size_t>(count);
        moves[idx] = ScoredMove{ttMove, moveGenerator_.heuristicMoveScore(board, ttMove, sideToMove)};
        orderScores[idx] = 10000000;
        ++count;
    }

    const int moveCap = (status == TacticalStatus::ForcedDefense)
                            ? 1
                            : ((depth >= 4) ? 18 : ((depth >= 2) ? 15 : 12));

    const int origAlpha = alpha;
    const Stone opp = opposite(sideToMove);
    int bestScore = -kInfScore;
    Move bestMove = kInvalidMove;
    int legalTried = 0;

    for (int i = 0; i < count; ++i) {
        // Incremental selection sort: pick highest-ordered move next.
        int bestIdx = i;
        int bestOrd = orderScores[static_cast<std::size_t>(i)];
        for (int j = i + 1; j < count; ++j) {
            const int candOrd = orderScores[static_cast<std::size_t>(j)];
            if (candOrd > bestOrd) {
                bestOrd = candOrd;
                bestIdx = j;
            }
        }
        if (bestIdx != i) {
            std::swap(moves[static_cast<std::size_t>(i)], moves[static_cast<std::size_t>(bestIdx)]);
            std::swap(orderScores[static_cast<std::size_t>(i)],
                      orderScores[static_cast<std::size_t>(bestIdx)]);
        }

        const ScoredMove sm = moves[static_cast<std::size_t>(i)];
        const Move m = sm.move;
        const bool isTactical = (sm.score >= kTacticalHeuristicThreshold);

        if (legalTried >= moveCap && !isTactical) {
            break;
        }

        if (lazyForbidden && status == TacticalStatus::Normal && m != ttMove &&
            renjuChecker_.isForbidden(board, m, sideToMove)) {
            continue;
        }

        if (!board.makeMove(m, sideToMove)) {
            continue;
        }
        evaluator_->onMakeMove(board, m, sideToMove);

        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
            pvLength_[p + 1U] = 0;
        } else {
            const int nextDepth = depth - 1 + ext;
            if (legalTried == 0) {
                score = -negamax(board, opp, nextDepth, -beta, -alpha, ply + 1, extensions + ext);
            } else {
                const bool canReduce =
                    (legalTried >= 4 && nextDepth >= 2 && ext == 0 && !isTactical && m != k0 &&
                     m != k1);
                const int reducedDepth = canReduce ? (nextDepth - 1) : nextDepth;

                score = -negamax(board, opp, reducedDepth, -alpha - 1, -alpha, ply + 1,
                                 extensions + ext);
                if (!timeUp_ && canReduce && score > alpha) {
                    score = -negamax(board, opp, nextDepth, -alpha - 1, -alpha, ply + 1,
                                     extensions + ext);
                }
                if (!timeUp_ && score > alpha && score < beta) {
                    score =
                        -negamax(board, opp, nextDepth, -beta, -alpha, ply + 1, extensions + ext);
                }
            }
        }

        board.unmakeMove();
        evaluator_->onUnmakeMove(board, m, sideToMove);

        if (timeUp_) {
            return 0;
        }

        ++legalTried;

        if (score > bestScore) {
            bestScore = score;
            bestMove = m;

            if (score > alpha) {
                alpha = score;

                pvTable_[p][0] = m;
                const int childLen = pvLength_[p + 1U];
                for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                    pvTable_[p][static_cast<std::size_t>(k + 1)] =
                        pvTable_[p + 1U][static_cast<std::size_t>(k)];
                }
                pvLength_[p] = std::min(childLen + 1, kMaxPly);

                if (alpha >= beta) {
                    if (!isTactical) {
                        recordKiller(ply, m);
                        recordHistory(sideToMove, m, depth);
                    }
                    break;
                }
            }
        }
    }

    if (legalTried == 0) {
        // Extreme fallback when all radius-2 candidates were forbidden for Black.
        const std::vector<Move> fallback = moveGenerator_.generate(board, sideToMove);
        if (fallback.empty()) {
            return 0;
        }
        const Move m = fallback.front();
        if (!board.makeMove(m, sideToMove)) {
            return 0;
        }
        evaluator_->onMakeMove(board, m, sideToMove);
        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
        } else {
            score = -negamax(board, opp, depth - 1, -beta, -alpha, ply + 1, extensions);
        }
        board.unmakeMove();
        evaluator_->onUnmakeMove(board, m, sideToMove);
        if (timeUp_) {
            return 0;
        }
        bestScore = score;
        bestMove = m;
    }

    if (!timeUp_) {
        TTBound bound = TTBound::Exact;
        if (bestScore <= origAlpha) {
            bound = TTBound::Upper;
        } else if (bestScore >= beta) {
            bound = TTBound::Lower;
        }
        tt_.store(hashKey, bestScore, depth, bound, bestMove, ply);
    }

    return bestScore;
}

IterativeDeepeningStrategy::RootSearchOutcome IterativeDeepeningStrategy::searchRoot(
    Board& board, Stone sideToMove, int depth, int alpha, int beta,
    const std::vector<Move>& rootOrder) {
    RootSearchOutcome outcome{};
    outcome.bestMove = rootOrder.front();
    outcome.bestScore = -kInfScore;
    outcome.scoredMoves.reserve(rootOrder.size());

    const int origAlpha = alpha;
    const Stone opp = opposite(sideToMove);
    int legalIdx = 0;

    for (std::size_t i = 0; i < rootOrder.size(); ++i) {
        const Move m = rootOrder[i];
        if (!isLegalMove(board, m, sideToMove)) {
            continue;
        }

        if (!board.makeMove(m, sideToMove)) {
            continue;
        }
        evaluator_->onMakeMove(board, m, sideToMove);

        ++nodes_;
        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - 1;
            pvLength_[1] = 0;
        } else if (legalIdx == 0) {
            score = -negamax(board, opp, depth - 1, -beta, -alpha, 1, 0);
        } else {
            score = -negamax(board, opp, depth - 1, -alpha - 1, -alpha, 1, 0);
            if (!timeUp_ && score > alpha && score < beta) {
                score = -negamax(board, opp, depth - 1, -beta, -alpha, 1, 0);
            }
        }

        board.unmakeMove();
        evaluator_->onUnmakeMove(board, m, sideToMove);

        if (timeUp_) {
            return outcome;
        }

        if (legalIdx == 0) {
            outcome.firstMoveCompleted = true;
        }
        ++legalIdx;

        outcome.scoredMoves.push_back(ScoredMove{m, score});

        if (score > outcome.bestScore) {
            outcome.bestScore = score;
            outcome.bestMove = m;

            outcome.pv.clear();
            outcome.pv.push_back(m);
            const int childLen = pvLength_[1];
            for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                outcome.pv.push_back(pvTable_[1][static_cast<std::size_t>(k)]);
            }
        }

        if (score > alpha) {
            alpha = score;
            if (alpha >= beta) {
                break;
            }
        }
    }

    outcome.completedFull = !timeUp_;

    if (outcome.completedFull && legalIdx > 0) {
        TTBound bound = TTBound::Exact;
        if (outcome.bestScore <= origAlpha) {
            bound = TTBound::Upper;
        } else if (outcome.bestScore >= beta) {
            bound = TTBound::Lower;
        }
        tt_.store(board.hashForSide(sideToMove), outcome.bestScore, depth, bound, outcome.bestMove,
                  0);
    }

    return outcome;
}

SearchResult IterativeDeepeningStrategy::chooseMove(const Board& board, Stone sideToMove,
                                                    const SearchContext& ctx) {
    SearchResult result{};
    result.stats.turn = ctx.turnNumber;
    result.stats.depth = 1;
    result.stats.vcf = false;
    result.stats.ttHitRate = 0.0;

    const TimePoint startPoint = (ctx.turnStart != TimePoint{}) ? ctx.turnStart : Clock::now();
    hardDeadline_ = (ctx.deadline != TimePoint{})
                        ? ctx.deadline
                        : (startPoint + std::chrono::milliseconds(ctx.hardTimeMs));
    softDeadline_ = (ctx.softDeadline != TimePoint{})
                        ? ctx.softDeadline
                        : (startPoint + std::chrono::milliseconds(ctx.softTimeMs));
    if (softDeadline_ > hardDeadline_) {
        softDeadline_ = hardDeadline_;
    }

    tt_.newGeneration();
    tt_.resetStats();
    ageHistory();
    for (auto& k : killers_) {
        k[0] = kInvalidMove;
        k[1] = kInvalidMove;
    }

    timeUp_ = false;
    nodes_ = 0;
    pvLength_.fill(0);

    const std::vector<Move> candidates = moveGenerator_.generate(board, sideToMove);
    result.stats.candidates = static_cast<int>(candidates.size());

    if (candidates.empty()) {
        result.move = kInvalidMove;
        return result;
    }

    Board work = board;
    evaluator_->reset(work);

    // Single legal/forced candidate shortcut.
    if (candidates.size() == 1U) {
        const Move m = candidates.front();
        work.makeMove(m, sideToMove);
        evaluator_->onMakeMove(work, m, sideToMove);
        int score = 0;
        if (winChecker_.checkWin(work, m, sideToMove)) {
            score = kMateScore - 1;
        } else {
            score = -evaluator_->evaluateCurrent(opposite(sideToMove));
        }
        work.unmakeMove();
        evaluator_->onUnmakeMove(work, m, sideToMove);

        result.move = m;
        result.stats.depth = 1;
        result.stats.nodes = 1;
        result.stats.score = score;
        result.stats.pv = {m};
        result.stats.topMoves = {ScoredMove{m, score}};
        result.stats.ttHitRate = tt_.hitRate();

        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - startPoint)
                .count();
        result.stats.timeMs = elapsed > 0 ? static_cast<int>(elapsed) : 0;
        result.stats.nps =
            (result.stats.timeMs <= 0)
                ? result.stats.nodes
                : (result.stats.nodes * 1000ULL) / static_cast<std::uint64_t>(result.stats.timeMs);
        return result;
    }

    const std::size_t rootCount =
        std::min<std::size_t>(candidates.size(), static_cast<std::size_t>(kMaxRootMoves));
    std::vector<Move> rootOrder(candidates.begin(),
                                candidates.begin() + static_cast<std::ptrdiff_t>(rootCount));

    // Promote prior-turn TT best move to front of rootOrder if legal.
    {
        int dummyScore = 0;
        Move rootTtMove = kInvalidMove;
        (void)tt_.probe(work.hashForSide(sideToMove), 0, -kInfScore, kInfScore, 0, dummyScore,
                        rootTtMove);
        if (rootTtMove.isValid() && isLegalMove(work, rootTtMove, sideToMove)) {
            auto it = std::find(rootOrder.begin(), rootOrder.end(), rootTtMove);
            if (it != rootOrder.end()) {
                std::rotate(rootOrder.begin(), it, it + 1);
            }
        }
    }

    Move completedMove = rootOrder.front();
    int completedScore = 0;
    int completedDepth = 0;
    std::vector<Move> completedPv = {completedMove};
    std::vector<ScoredMove> completedTopMoves = {ScoredMove{completedMove, 0}};

    for (int depth = 1; depth <= maxDepth_; ++depth) {
        RootSearchOutcome outcome{};

        const bool useAspiration =
            (depth >= 4 && completedDepth >= 3 && std::abs(completedScore) < kMateThreshold);

        if (!useAspiration) {
            outcome = searchRoot(work, sideToMove, depth, -kInfScore, kInfScore, rootOrder);
            if (timeUp_) {
                // Safe partial-depth PV handling (spec §6.2.3):
                // Once root move #0 (prior PV) finished cleanly at depth `d`, it established
                // the updated depth-`d` baseline. Adopt the depth-`d` best move even if
                // `outcome.bestScore <= completedScore` (captures valid fail-low rescue moves).
                if (outcome.firstMoveCompleted && outcome.bestMove.isValid() &&
                    isLegalMove(work, outcome.bestMove, sideToMove)) {
                    completedMove = outcome.bestMove;
                    completedScore = outcome.bestScore;
                    if (!outcome.pv.empty()) {
                        completedPv = outcome.pv;
                    }
                }
                break;
            }
        } else {
            int delta = 2500;
            int alpha = std::max(-kInfScore, completedScore - delta);
            int beta = std::min(kInfScore, completedScore + delta);
            bool fullWindowUsed = false;

            while (true) {
                outcome = searchRoot(work, sideToMove, depth, alpha, beta, rootOrder);
                if (timeUp_) {
                    if (fullWindowUsed && outcome.firstMoveCompleted &&
                        outcome.bestMove.isValid() &&
                        isLegalMove(work, outcome.bestMove, sideToMove)) {
                        completedMove = outcome.bestMove;
                        completedScore = outcome.bestScore;
                        if (!outcome.pv.empty()) {
                            completedPv = outcome.pv;
                        }
                    }
                    break;
                }

                if (outcome.bestScore <= alpha && alpha > -kInfScore) {
                    delta *= 4;
                    if (delta >= 50000) {
                        alpha = -kInfScore;
                        beta = kInfScore;
                        fullWindowUsed = true;
                    } else {
                        alpha = std::max(-kInfScore, completedScore - delta);
                    }
                } else if (outcome.bestScore >= beta && beta < kInfScore) {
                    delta *= 4;
                    if (delta >= 50000) {
                        alpha = -kInfScore;
                        beta = kInfScore;
                        fullWindowUsed = true;
                    } else {
                        beta = std::min(kInfScore, completedScore + delta);
                    }
                } else {
                    break;
                }
            }

            if (timeUp_) {
                break;
            }
        }

        // Depth `depth` completed cleanly!
        if (outcome.bestMove.isValid() && isLegalMove(work, outcome.bestMove, sideToMove)) {
            completedMove = outcome.bestMove;
            completedScore = outcome.bestScore;
            completedDepth = depth;
            if (!outcome.pv.empty()) {
                completedPv = outcome.pv;
            }
            if (!outcome.scoredMoves.empty()) {
                std::vector<ScoredMove> sorted = outcome.scoredMoves;
                std::stable_sort(sorted.begin(), sorted.end(),
                                 [](const ScoredMove& a, const ScoredMove& b) {
                                     return a.score > b.score;
                                 });
                const std::size_t topN = std::min<std::size_t>(sorted.size(), 5U);
                completedTopMoves.assign(sorted.begin(),
                                         sorted.begin() + static_cast<std::ptrdiff_t>(topN));

                // Reorder rootOrder for the next depth: PV move first, preserving all candidates.
                std::vector<Move> nextOrder;
                nextOrder.reserve(rootOrder.size());
                nextOrder.push_back(completedMove);
                for (const ScoredMove& sm : sorted) {
                    if (sm.move != completedMove) {
                        nextOrder.push_back(sm.move);
                    }
                }
                for (const Move m : rootOrder) {
                    if (std::find(nextOrder.begin(), nextOrder.end(), m) == nextOrder.end()) {
                        nextOrder.push_back(m);
                    }
                }
                rootOrder = std::move(nextOrder);
            }
        }

        // Stop early on forced mate or soft time limit.
        if (std::abs(completedScore) >= kMateThreshold) {
            break;
        }
        const TimePoint now = Clock::now();
        if (now >= softDeadline_ || now >= hardDeadline_) {
            break;
        }
    }

    // Final safety legality check before returning.
    if (!isLegalMove(work, completedMove, sideToMove)) {
        completedMove = candidates.front();
    }

    result.move = completedMove;
    result.stats.depth = std::max(completedDepth, 1);
    result.stats.nodes = nodes_;
    result.stats.score = completedScore;
    result.stats.pv = completedPv;
    result.stats.topMoves = completedTopMoves;
    result.stats.ttHitRate = tt_.hitRate();

    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - startPoint).count();
    result.stats.timeMs = elapsed > 0 ? static_cast<int>(elapsed) : 0;
    result.stats.nps =
        (result.stats.timeMs <= 0)
            ? result.stats.nodes
            : (result.stats.nodes * 1000ULL) / static_cast<std::uint64_t>(result.stats.timeMs);

    return result;
}

}  // namespace omok
