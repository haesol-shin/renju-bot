#pragma once

#include <array>

#include "omok/board.hpp"
#include "omok/types.hpp"

namespace omok {

class RenjuRuleChecker {
public:
    explicit RenjuRuleChecker(RuleConfig config = {}) noexcept : config_(config) {}

    // Evaluates whether placing `stone` on empty cell `m` is forbidden under RIF Renju rules.
    // Operates strictly on a stack-allocated 15x15 grid buffer (zero heap allocation, noexcept)
    // and never leaves `board` mutated.
    ForbiddenType checkForbidden(const Board& board, Move m, Stone stone) const noexcept;
    bool isForbidden(const Board& board, Move m, Stone stone) const noexcept;

    const RuleConfig& ruleConfig() const noexcept { return config_; }

private:
    using Grid = std::array<Stone, kBoardCells>;

    ForbiddenType checkForbiddenImpl(Grid& work, Move m, int depth) const noexcept;

    static int countConsecutive(const Grid& grid, Move m, int dr, int dc, Stone s) noexcept;
    static int countFoursOnLine(const Grid& grid, Move m, int dr, int dc, Stone s) noexcept;
    bool hasValidOpenThreeOnLine(Grid& work, Move m, int dr, int dc, Stone s,
                                 int depth) const noexcept;
    static bool makesOpenFourWithMove(const Grid& grid, Move origin, Move extra, int dr, int dc,
                                      Stone s) noexcept;

    RuleConfig config_{};
};

}  // namespace omok
