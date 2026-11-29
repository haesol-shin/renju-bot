#pragma once

#include <memory>
#include <string_view>

#include "omok/move_strategy.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/types.hpp"
#include "omok/win_checker.hpp"

namespace omok {

struct EngineDeps {
    const WinChecker& winChecker;
    const RenjuRuleChecker& renjuChecker;
};

class StrategyFactory {
public:
    static std::unique_ptr<IMoveStrategy> create(std::string_view name, const EngineDeps& deps,
                                                 const BotConfig& config);
};

}  // namespace omok
