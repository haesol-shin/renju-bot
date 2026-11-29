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

class ISearchEvaluator : public IEvaluator {
public:
    ~ISearchEvaluator() override = default;

    virtual void reset(const Board& board) = 0;
    virtual void onMakeMove(const Board& board, Move m, Stone s) = 0;
    virtual void onUnmakeMove(const Board& board, Move m, Stone s) = 0;
    virtual int evaluateCurrent(Stone perspective) const = 0;
};

}  // namespace omok
