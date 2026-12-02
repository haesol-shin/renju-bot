#pragma once

#include "omok/evaluator.hpp"
#include "omok/pattern4.hpp"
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
    int comboCells = 0;  // cells creating a 4-3 (white: also 3-3 / 4-4); filled by applyCellThreats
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

    // Folds per-cell threat counts (pattern4) into line-based counts: open threes without a
    // legal open-four cell are demoted to closed threes, and `comboCells` is filled in.
    static void applyCellThreats(PatternCounts& counts, const pattern4::CellCounts& cells,
                                 bool forbiddenColour) noexcept;

    const RuleConfig& ruleConfig() const noexcept { return config_; }

private:
    RuleConfig config_{};
};

}  // namespace omok
