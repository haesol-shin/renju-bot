#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

#include "omok/evaluator.hpp"
#include "omok/move_generator.hpp"
#include "omok/move_strategy.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/types.hpp"
#include "omok/win_checker.hpp"

namespace omok {

class AlphaBetaStrategy : public IMoveStrategy {
public:
    static constexpr int kDefaultDepth = 4;
    static constexpr int kDefaultBranching = 12;
    static constexpr int kDefaultRootBranching = 16;
    static constexpr int kMaxPly = 16;

    AlphaBetaStrategy(const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker,
                      std::unique_ptr<IEvaluator> evaluator, int maxDepth = kDefaultDepth,
                      int maxBranching = kDefaultBranching);

    std::string_view name() const noexcept override { return "alphabeta"; }

    SearchResult chooseMove(const Board& board, Stone sideToMove,
                            const SearchContext& ctx) override;

private:
    int negamax(Board& board, Stone sideToMove, int depth, int alpha, int beta, int ply);
    bool checkTimeout() noexcept;

    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;
    CandidateMoveGenerator moveGenerator_;
    std::unique_ptr<IEvaluator> evaluator_;

    int maxDepth_ = kDefaultDepth;
    int maxBranching_ = kDefaultBranching;

    TimePoint hardDeadline_{};
    bool hasDeadline_ = false;
    bool timeUp_ = false;
    std::uint64_t nodes_ = 0;

    std::array<std::array<ScoredMove, kBoardCells>, kMaxPly> moveBuf_{};
    std::array<std::array<Move, kMaxPly>, kMaxPly> pvTable_{};
    std::array<int, kMaxPly> pvLength_{};
};

}  // namespace omok
