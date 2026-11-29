#include "omok/alphabeta_strategy.hpp"

#include <algorithm>
#include <utility>
#include <vector>

namespace omok {

namespace {

constexpr int kInfScore = 10000000;
constexpr int kMateScore = IEvaluator::kWinScore;
constexpr std::uint64_t kTimeCheckMask = 511ULL;  // Check steady_clock every 512 nodes.

}  // namespace

AlphaBetaStrategy::AlphaBetaStrategy(const WinChecker& winChecker,
                                     const RenjuRuleChecker& renjuChecker,
                                     std::unique_ptr<IEvaluator> evaluator, int maxDepth,
                                     int maxBranching)
    : winChecker_(winChecker),
      renjuChecker_(renjuChecker),
      moveGenerator_(winChecker, renjuChecker),
      evaluator_(std::move(evaluator)),
      maxDepth_(std::clamp(maxDepth, 1, kMaxPly - 2)),
      maxBranching_(std::clamp(maxBranching, 4, kBoardCells)) {}

bool AlphaBetaStrategy::checkTimeout() noexcept {
    if (timeUp_) {
        return true;
    }
    if (hasDeadline_ && (nodes_ & kTimeCheckMask) == 0ULL) {
        if (Clock::now() >= hardDeadline_) {
            timeUp_ = true;
            return true;
        }
    }
    return false;
}

int AlphaBetaStrategy::negamax(Board& board, Stone sideToMove, int depth, int alpha, int beta,
                               int ply) {
    pvLength_[static_cast<std::size_t>(ply)] = 0;
    ++nodes_;
    if (checkTimeout()) {
        return 0;
    }

    if (board.isFull()) {
        return 0;
    }

    if (depth <= 0 || ply >= kMaxPly - 1) {
        return evaluator_->evaluate(board, sideToMove);
    }

    auto& moves = moveBuf_[static_cast<std::size_t>(ply)];
    int count = 0;
    const bool lazyForbidden = (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
    const TacticalStatus status =
        moveGenerator_.generateForSearch(board, sideToMove, moves, count, lazyForbidden);

    if (status == TacticalStatus::ImmediateWin) {
        pvTable_[static_cast<std::size_t>(ply)][0] = moves[0].move;
        pvLength_[static_cast<std::size_t>(ply)] = 1;
        return kMateScore - (ply + 1);
    }

    if (status == TacticalStatus::OpponentUnstoppable) {
        return -(kMateScore - (ply + 2));
    }

    if (count == 0) {
        return 0;
    }

    const int cap = (status == TacticalStatus::ForcedDefense)
                        ? 1
                        : std::min(count, maxBranching_);

    const Stone opp = opposite(sideToMove);
    int bestScore = -kInfScore;
    int legalTried = 0;

    for (int i = 0; i < count; ++i) {
        // On-the-fly selection of highest heuristic score among remaining moves.
        int bestIdx = i;
        int bestHeuristic = moves[static_cast<std::size_t>(i)].score;
        for (int j = i + 1; j < count; ++j) {
            if (moves[static_cast<std::size_t>(j)].score > bestHeuristic) {
                bestHeuristic = moves[static_cast<std::size_t>(j)].score;
                bestIdx = j;
            }
        }
        if (bestIdx != i) {
            std::swap(moves[static_cast<std::size_t>(i)], moves[static_cast<std::size_t>(bestIdx)]);
        }

        const ScoredMove sm = moves[static_cast<std::size_t>(i)];
        const Move m = sm.move;

        if (legalTried >= cap && sm.score < 3500) {
            break;
        }

        if (lazyForbidden && status == TacticalStatus::Normal &&
            renjuChecker_.isForbidden(board, m, sideToMove)) {
            continue;
        }

        if (!board.makeMove(m, sideToMove)) {
            continue;
        }

        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
            pvLength_[static_cast<std::size_t>(ply + 1)] = 0;
        } else {
            score = -negamax(board, opp, depth - 1, -beta, -alpha, ply + 1);
        }

        board.unmakeMove();

        if (timeUp_) {
            return 0;
        }

        ++legalTried;
        if (score > bestScore) {
            bestScore = score;
            if (score > alpha) {
                alpha = score;
                const std::size_t p = static_cast<std::size_t>(ply);
                const std::size_t child = static_cast<std::size_t>(ply + 1);
                pvTable_[p][0] = m;
                const int childLen = pvLength_[child];
                for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                    pvTable_[p][static_cast<std::size_t>(k + 1)] =
                        pvTable_[child][static_cast<std::size_t>(k)];
                }
                pvLength_[p] = std::min(childLen + 1, kMaxPly);

                if (alpha >= beta) {
                    return alpha;
                }
            }
        }
    }

    if (legalTried == 0) {
        // Fallback when all radius-2 candidates were forbidden.
        const std::vector<Move> fallback = moveGenerator_.generate(board, sideToMove);
        if (fallback.empty()) {
            return 0;
        }
        const Move m = fallback.front();
        if (!board.makeMove(m, sideToMove)) {
            return 0;
        }
        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
        } else {
            score = -negamax(board, opp, depth - 1, -beta, -alpha, ply + 1);
        }
        board.unmakeMove();
        return timeUp_ ? 0 : score;
    }

    return bestScore;
}

SearchResult AlphaBetaStrategy::chooseMove(const Board& board, Stone sideToMove,
                                           const SearchContext& ctx) {
    SearchResult result{};
    result.stats.turn = ctx.turnNumber;
    result.stats.depth = 1;
    result.stats.vcf = false;
    result.stats.ttHitRate = 0.0;

    const TimePoint startPoint = (ctx.turnStart != TimePoint{}) ? ctx.turnStart : Clock::now();
    hasDeadline_ = (ctx.deadline != TimePoint{});
    hardDeadline_ = hasDeadline_ ? ctx.deadline
                                 : (startPoint + std::chrono::milliseconds(ctx.hardTimeMs));
    if (!hasDeadline_ && ctx.hardTimeMs > 0) {
        hasDeadline_ = true;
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
    const Stone opp = opposite(sideToMove);

    // Single legal/forced candidate shortcut.
    if (candidates.size() == 1U) {
        const Move m = candidates.front();
        work.makeMove(m, sideToMove);
        int score = 0;
        if (winChecker_.checkWin(work, m, sideToMove)) {
            score = kMateScore - 1;
        } else {
            score = -evaluator_->evaluate(work, opp);
        }
        work.unmakeMove();

        result.move = m;
        result.stats.depth = 1;
        result.stats.nodes = 1;
        result.stats.score = score;
        result.stats.pv = {m};
        result.stats.topMoves = {ScoredMove{m, score}};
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

    const std::size_t rootLimit =
        std::min<std::size_t>(candidates.size(), static_cast<std::size_t>(kDefaultRootBranching));

    Move bestMove = candidates.front();
    int bestScore = -kInfScore;
    int alpha = -kInfScore;
    const int beta = kInfScore;
    std::vector<Move> bestPv = {bestMove};
    std::vector<ScoredMove> rootScored;
    rootScored.reserve(rootLimit);

    int completedMoves = 0;
    for (std::size_t i = 0; i < rootLimit; ++i) {
        const Move m = candidates[i];
        if (!work.isEmpty(m) || renjuChecker_.isForbidden(work, m, sideToMove)) {
            continue;
        }

        if (!work.makeMove(m, sideToMove)) {
            continue;
        }

        ++nodes_;
        int score = 0;
        if (winChecker_.checkWin(work, m, sideToMove)) {
            score = kMateScore - 1;
            pvLength_[1] = 0;
        } else {
            score = -negamax(work, opp, maxDepth_ - 1, -beta, -alpha, 1);
        }

        work.unmakeMove();

        if (timeUp_) {
            break;
        }

        ++completedMoves;
        rootScored.push_back(ScoredMove{m, score});

        if (score > bestScore) {
            bestScore = score;
            bestMove = m;
            bestPv.clear();
            bestPv.push_back(m);
            const int childLen = pvLength_[1];
            for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                bestPv.push_back(pvTable_[1][static_cast<std::size_t>(k)]);
            }
        }
        if (score > alpha) {
            alpha = score;
        }
        if (bestScore >= kMateScore - 2) {
            break;
        }
    }

    result.move = bestMove;
    result.stats.depth = (completedMoves > 0) ? maxDepth_ : 1;
    result.stats.nodes = nodes_;
    result.stats.score = (completedMoves > 0) ? bestScore : 0;
    result.stats.pv = bestPv;

    if (!rootScored.empty()) {
        std::stable_sort(rootScored.begin(), rootScored.end(),
                         [](const ScoredMove& a, const ScoredMove& b) {
                             return a.score > b.score;
                         });
        const std::size_t topCount = std::min<std::size_t>(rootScored.size(), 5U);
        result.stats.topMoves.assign(rootScored.begin(),
                                     rootScored.begin() + static_cast<std::ptrdiff_t>(topCount));
    } else {
        result.stats.topMoves = {ScoredMove{bestMove, result.stats.score}};
    }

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
