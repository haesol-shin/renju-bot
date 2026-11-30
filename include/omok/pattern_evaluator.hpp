#pragma once

#include "omok/evaluator.hpp"
#include "omok/types.hpp"

namespace omok {

struct PatternCounts {
    int five = 0;
    int openFour = 0;
    int closedFour = 0;
    int openThree = 0;
    int closedThree = 0;
    int openTwo = 0;
    int closedTwo = 0;
};

class PatternEvaluator : public IEvaluator {
public:
    explicit PatternEvaluator(RuleConfig config = {}) noexcept : config_(config) {}

    int evaluate(const Board& board, Stone perspective) const override;

    static void scanLine(const Stone* line, int len, Stone stone, bool forbidOverline,
                         PatternCounts& counts) noexcept;
    static int scoreSide(const PatternCounts& own, const PatternCounts& opp, int ownCenterBonus,
                         int oppCenterBonus) noexcept;
    static int scoreSideForColor(const PatternCounts& own, const PatternCounts& opp,
                                 int ownCenterBonus, int oppCenterBonus, Stone ownStone,
                                 Stone forbiddenStone) noexcept;
    static int centerBonus(int r, int c) noexcept;

    const RuleConfig& ruleConfig() const noexcept { return config_; }

private:
    RuleConfig config_{};
};

}  // namespace omok
