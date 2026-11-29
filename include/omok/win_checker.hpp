#pragma once

#include "omok/board.hpp"
#include "omok/types.hpp"

namespace omok {

class WinChecker {
public:
    explicit WinChecker(RuleConfig config = {}) noexcept : config_(config) {}

    bool checkWin(const Board& board, Move lastMove, Stone stone) const noexcept;
    bool isExactFive(const Board& board, Move m, Stone stone) const noexcept;
    bool isFiveOrMore(const Board& board, Move m, Stone stone) const noexcept;

    // Evaluates whether placing `stone` on empty cell `m` would immediately win,
    // without mutating `board`.
    bool wouldWin(const Board& board, Move m, Stone stone) const noexcept;
    bool wouldMakeExactFive(const Board& board, Move m, Stone stone) const noexcept;
    bool wouldMakeFiveOrMore(const Board& board, Move m, Stone stone) const noexcept;

    const RuleConfig& ruleConfig() const noexcept { return config_; }

private:
    static int countLineLengthAssumingPlaced(const Board& board, Move m, int dr, int dc,
                                             Stone stone) noexcept;

    RuleConfig config_{};
};

}  // namespace omok
