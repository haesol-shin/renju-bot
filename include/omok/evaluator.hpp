#pragma once

#include "omok/board.hpp"
#include "omok/types.hpp"

namespace omok {

inline constexpr int kEvaluatorWinScore = 1000000;

class IEvaluator {
public:
    static constexpr int kWinScore = kEvaluatorWinScore;

    virtual ~IEvaluator() = default;

    // Evaluates the board from `perspective`'s point of view (assuming `perspective` is to move).
    virtual int evaluate(const Board& board, Stone perspective) const = 0;
};

// O(1) tactical snapshot of the current position from one side's point of view.
// "Four" = open four + closed four; a zero count guarantees the pattern is absent
// (counts may over-estimate, e.g. forbidden-point false threats, but never under-estimate).
struct TacticalSummary {
    int ownFive = 0;
    int oppFive = 0;
    int ownFour = 0;
    int oppFour = 0;
    int ownOpenThree = 0;
    int oppOpenThree = 0;
    int ownClosedThree = 0;
    int oppClosedThree = 0;
};

class ISearchEvaluator : public IEvaluator {
public:
    ~ISearchEvaluator() override = default;

    virtual TacticalSummary tacticalSummary(Stone perspective) const = 0;

    virtual void reset(const Board& board) = 0;
    virtual void onMakeMove(const Board& board, Move m, Stone s) = 0;
    virtual void onUnmakeMove(const Board& board, Move m, Stone s) = 0;
    virtual int evaluateCurrent(Stone perspective) const = 0;
};

}  // namespace omok
