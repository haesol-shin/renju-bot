#include "omok/time_manager.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace omok {

void TimeManager::startTurn(const SearchContext& ctx) noexcept {
    startPoint_ = (ctx.turnStart != TimePoint{}) ? ctx.turnStart : Clock::now();
    hardDeadline_ = (ctx.deadline != TimePoint{})
                        ? ctx.deadline
                        : (startPoint_ + std::chrono::milliseconds(ctx.hardTimeMs));

    const std::int64_t rawHardMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(hardDeadline_ - startPoint_).count();
    hardBudgetMs_ = (rawHardMs > 0) ? static_cast<int>(rawHardMs) : 0;

    int rawSoftMs = ctx.softTimeMs;
    if (ctx.softDeadline != TimePoint{}) {
        const std::int64_t diffMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(ctx.softDeadline - startPoint_)
                .count();
        rawSoftMs = (diffMs > 0) ? static_cast<int>(diffMs) : 0;
    }

    baseSoftMs_ = std::clamp(rawSoftMs, 0, hardBudgetMs_);
    currentSoftDeadline_ =
        std::min(hardDeadline_, startPoint_ + std::chrono::milliseconds(baseSoftMs_));
}

bool TimeManager::shouldStopAfterDepth(int completedDepth, Move bestMove, Move prevBestMove,
                                       int score, int prevScore, int secondBestScore,
                                       int& stableCount) noexcept {
    const bool pvChanged = (prevBestMove.isValid() && bestMove != prevBestMove);
    const bool scoreDrop = (completedDepth >= 4 && (prevScore - score) >= 1500);

    int targetSoftMs = baseSoftMs_;
    if (pvChanged || scoreDrop) {
        stableCount = 0;
        const int extended = (baseSoftMs_ * 140) / 100;
        const int safetyMargin =
            (hardBudgetMs_ >= 1650) ? 350 : std::max(1, (hardBudgetMs_ * 22) / 100);
        const int hardCap = std::max(baseSoftMs_, hardBudgetMs_ - safetyMargin);
        const int nominalCap = (baseSoftMs_ == 900) ? 1250 : extended;
        targetSoftMs = std::min({extended, hardCap, nominalCap});
    } else {
        ++stableCount;
        if (stableCount >= 3 && completedDepth >= 5 && (score - secondBestScore) >= 800) {
            targetSoftMs = (baseSoftMs_ * 78) / 100;
        } else {
            targetSoftMs = baseSoftMs_;
        }
    }

    targetSoftMs = std::clamp(targetSoftMs, 0, hardBudgetMs_);
    currentSoftDeadline_ =
        std::min(hardDeadline_, startPoint_ + std::chrono::milliseconds(targetSoftMs));

    const TimePoint now = Clock::now();
    return (now >= currentSoftDeadline_) || (now >= hardDeadline_);
}

}  // namespace omok
