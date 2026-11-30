#pragma once

#include "omok/types.hpp"

namespace omok {

// Manages per-turn soft and hard time budgets for iterative deepening.
// Hard deadline is strictly immutable once initialized in startTurn().
class TimeManager {
public:
    void startTurn(const SearchContext& ctx) noexcept;

    // Evaluates whether iterative deepening should stop after completing `completedDepth`.
    // Dynamically extends the soft budget on PV instability or sharp score drops
    // (strictly bounded below hardDeadline_), and allows early stop on stable dominant moves.
    bool shouldStopAfterDepth(int completedDepth, Move bestMove, Move prevBestMove, int score,
                              int prevScore, int secondBestScore, int& stableCount) noexcept;

    TimePoint startPoint() const noexcept { return startPoint_; }
    TimePoint hardDeadline() const noexcept { return hardDeadline_; }
    TimePoint currentSoftDeadline() const noexcept { return currentSoftDeadline_; }
    int hardBudgetMs() const noexcept { return hardBudgetMs_; }
    int baseSoftMs() const noexcept { return baseSoftMs_; }
    bool isHardTimeUp() const noexcept { return Clock::now() >= hardDeadline_; }

private:
    TimePoint startPoint_{};
    TimePoint hardDeadline_{};
    TimePoint currentSoftDeadline_{};
    int hardBudgetMs_ = 1650;
    int baseSoftMs_ = 900;
};

}  // namespace omok
