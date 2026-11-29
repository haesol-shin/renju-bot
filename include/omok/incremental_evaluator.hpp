#pragma once

#include <array>

#include "omok/evaluator.hpp"
#include "omok/pattern_evaluator.hpp"
#include "omok/types.hpp"

namespace omok {

class IncrementalPatternEvaluator : public ISearchEvaluator {
public:
    static constexpr int kLineCount = 72;  // 15 rows + 15 cols + 21 main diags + 21 anti-diags

    explicit IncrementalPatternEvaluator(RuleConfig config = {}) noexcept;

    // Stateless IEvaluator fallback.
    int evaluate(const Board& board, Stone perspective) const override;

    // Stateful ISearchEvaluator API:
    // - reset(board): full 72-line initialization.
    // - onMakeMove(boardAfterMove, m, s): updates ONLY the <=4 lines passing through m.
    // - onUnmakeMove(boardAfterUnmake, m, s): updates ONLY the <=4 lines passing through m.
    void reset(const Board& board) override;
    void onMakeMove(const Board& board, Move m, Stone s) override;
    void onUnmakeMove(const Board& board, Move m, Stone s) override;
    int evaluateCurrent(Stone perspective) const override;

    const PatternCounts& blackCounts() const noexcept { return totalBlack_; }
    const PatternCounts& whiteCounts() const noexcept { return totalWhite_; }

private:
    void updateLine(const Board& board, int lineId) noexcept;
    void updateLinesThrough(const Board& board, Move m) noexcept;

    RuleConfig config_{};
    bool blackForbidOverline_ = true;
    bool whiteForbidOverline_ = false;

    std::array<PatternCounts, kLineCount> lineBlack_{};
    std::array<PatternCounts, kLineCount> lineWhite_{};
    PatternCounts totalBlack_{};
    PatternCounts totalWhite_{};
    int blackCenter_ = 0;
    int whiteCenter_ = 0;
};

}  // namespace omok
