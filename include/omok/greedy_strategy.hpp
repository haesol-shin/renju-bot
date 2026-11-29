#pragma once

#include <memory>
#include <string_view>

#include "omok/evaluator.hpp"
#include "omok/move_generator.hpp"
#include "omok/move_strategy.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/win_checker.hpp"

namespace omok {

class GreedyStrategy : public IMoveStrategy {
public:
    GreedyStrategy(const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker,
                   std::unique_ptr<IEvaluator> evaluator);

    std::string_view name() const noexcept override { return "greedy"; }

    SearchResult chooseMove(const Board& board, Stone sideToMove,
                            const SearchContext& ctx) override;

private:
    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;
    CandidateMoveGenerator moveGenerator_;
    std::unique_ptr<IEvaluator> evaluator_;
};

}  // namespace omok
