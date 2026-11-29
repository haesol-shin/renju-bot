#include "omok/greedy_strategy.hpp"

#include <algorithm>
#include <utility>
#include <vector>

namespace omok {

GreedyStrategy::GreedyStrategy(const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker,
                               std::unique_ptr<IEvaluator> evaluator)
    : winChecker_(winChecker),
      renjuChecker_(renjuChecker),
      moveGenerator_(winChecker, renjuChecker),
      evaluator_(std::move(evaluator)) {}

SearchResult GreedyStrategy::chooseMove(const Board& board, Stone sideToMove,
                                        const SearchContext& ctx) {
    SearchResult result{};
    result.stats.turn = ctx.turnNumber;
    result.stats.depth = 1;
    result.stats.vcf = false;
    result.stats.ttHitRate = 0.0;

    const std::vector<Move> candidates = moveGenerator_.generate(board, sideToMove);
    result.stats.candidates = static_cast<int>(candidates.size());

    if (candidates.empty()) {
        result.move = kInvalidMove;
        return result;
    }

    Board work = board;
    const Stone opp = opposite(sideToMove);
    std::vector<ScoredMove> scored;
    scored.reserve(candidates.size());

    std::uint64_t nodes = 0;
    const bool hasDeadline = (ctx.deadline != TimePoint{});

    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const Move m = candidates[i];
        if (!work.makeMove(m, sideToMove)) {
            continue;
        }

        int score = 0;
        if (winChecker_.checkWin(work, m, sideToMove)) {
            score = IEvaluator::kWinScore;
        } else {
            score = -evaluator_->evaluate(work, opp);
        }

        work.unmakeMove();
        ++nodes;
        scored.push_back(ScoredMove{m, score});

        if (score >= IEvaluator::kWinScore) {
            break;
        }
        if (hasDeadline && i >= 1 && Clock::now() >= ctx.deadline) {
            break;
        }
    }

    if (scored.empty()) {
        result.move = candidates.front();
        result.stats.nodes = nodes;
    } else {
        std::stable_sort(scored.begin(), scored.end(),
                         [](const ScoredMove& a, const ScoredMove& b) {
                             return a.score > b.score;
                         });

        result.move = scored.front().move;
        result.stats.score = scored.front().score;
        result.stats.nodes = nodes;
        result.stats.pv = {result.move};

        const std::size_t topCount = std::min<std::size_t>(scored.size(), 5U);
        result.stats.topMoves.assign(scored.begin(),
                                     scored.begin() + static_cast<std::ptrdiff_t>(topCount));
    }

    if (ctx.turnStart != TimePoint{}) {
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - ctx.turnStart)
                .count();
        result.stats.timeMs = elapsed > 0 ? static_cast<int>(elapsed) : 0;
    } else {
        result.stats.timeMs = 0;
    }

    if (result.stats.timeMs <= 0) {
        result.stats.nps = result.stats.nodes;
    } else {
        result.stats.nps =
            (result.stats.nodes * 1000ULL) / static_cast<std::uint64_t>(result.stats.timeMs);
    }

    return result;
}

}  // namespace omok
