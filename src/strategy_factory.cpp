#include "omok/strategy_factory.hpp"

#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>

#include "omok/alphabeta_strategy.hpp"
#include "omok/greedy_strategy.hpp"
#include "omok/id_tt_strategy.hpp"
#include "omok/incremental_evaluator.hpp"
#include "omok/pattern_evaluator.hpp"
#include "omok/vcf_strategy.hpp"

namespace omok {

std::unique_ptr<IMoveStrategy> StrategyFactory::create(std::string_view name,
                                                       const EngineDeps& deps,
                                                       const BotConfig& config) {
    if (name == "greedy") {
        auto evaluator = std::make_unique<PatternEvaluator>(config.ruleConfig);
        return std::make_unique<GreedyStrategy>(deps.winChecker, deps.renjuChecker,
                                                std::move(evaluator));
    }
    if (name == "alphabeta") {
        auto evaluator = std::make_unique<PatternEvaluator>(config.ruleConfig);
        return std::make_unique<AlphaBetaStrategy>(deps.winChecker, deps.renjuChecker,
                                                   std::move(evaluator));
    }
    if (name == "id_tt") {
        auto evaluator = std::make_unique<IncrementalPatternEvaluator>(config.ruleConfig);
        const std::size_t ttMb =
            config.ttMb > 0 ? static_cast<std::size_t>(config.ttMb)
                            : TranspositionTable::kDefaultSizeMb;
        return std::make_unique<IterativeDeepeningStrategy>(deps.winChecker, deps.renjuChecker,
                                                            std::move(evaluator), ttMb);
    }
    if (name == "vcf" || name == "best") {
        auto evaluator = std::make_unique<IncrementalPatternEvaluator>(config.ruleConfig);
        const std::size_t ttMb =
            config.ttMb > 0 ? static_cast<std::size_t>(config.ttMb)
                            : TranspositionTable::kDefaultSizeMb;
        return std::make_unique<VcfSearchStrategy>(deps.winChecker, deps.renjuChecker,
                                                   std::move(evaluator), ttMb);
    }
    throw std::invalid_argument("unknown strategy: " + std::string(name));
}

}  // namespace omok
