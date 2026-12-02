#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "omok/evaluator.hpp"
#include "omok/pattern_evaluator.hpp"
#include "omok/types.hpp"

namespace omok {

class IncrementalPatternEvaluator final : public ISearchEvaluator {
public:
    static constexpr int kLineCount = 72;  // 15 rows + 15 cols + 21 main diags + 21 anti-diags
    static constexpr int kMaxUndoDepth = 256;

    explicit IncrementalPatternEvaluator(RuleConfig config = {}) noexcept;

    // Stateless IEvaluator fallback.
    int evaluate(const Board& board, Stone perspective) const override;

    // Stateful ISearchEvaluator API:
    // - reset(board): full 72-line initialization.
    // - onMakeMove(boardAfterMove, m, s): updates ONLY the <=4 lines passing through m and pushes undo state.
    // - onUnmakeMove(boardAfterUnmake, m, s): restores previous counts in O(1) via undo stack.
    void reset(const Board& board) override;
    void onMakeMove(const Board& board, Move m, Stone s) override;
    void onUnmakeMove(const Board& board, Move m, Stone s) override;
    int evaluateCurrent(Stone perspective) const override;
    TacticalSummary tacticalSummary(Stone perspective) const override;

    const PatternCounts& blackCounts() const noexcept { return totalBlack_; }
    const PatternCounts& whiteCounts() const noexcept { return totalWhite_; }

    // Threat grade the colour would create by playing the (empty) cell; Grade::None otherwise.
    pattern4::Grade cellGrade(Stone colour, Move m) const noexcept;
    const pattern4::CellCounts& cellCounts(Stone colour) const noexcept {
        return cellCounts_[colour == Stone::Black ? 0U : 1U];
    }

private:
    static constexpr int kPatternCacheBits = 12;
    static constexpr std::size_t kPatternCacheSize = std::size_t{1} << kPatternCacheBits;

    struct PackedCounts {
        std::uint8_t five = 0;
        std::uint8_t openFour = 0;
        std::uint8_t closedFour = 0;
        std::uint8_t openThree = 0;
        std::uint8_t closedThree = 0;
        std::uint8_t openTwo = 0;
        std::uint8_t closedTwo = 0;
        std::uint8_t pad = 0;
    };
    static_assert(sizeof(PackedCounts) == 8, "PackedCounts must be 8 bytes");

    // Direct-mapped line-pattern cache slot (key 0 == empty; valid keys always contain walls).
    struct PatternCacheSlot {
        std::uint64_t key = 0ULL;
        PackedCounts black{};
        PackedCounts white{};
    };

    static PackedCounts packCounts(const PatternCounts& c) noexcept;
    static void addPacked(PatternCounts& total, const PackedCounts& p) noexcept;

    struct CellUndoEntry {
        std::uint8_t cell = 0;
        std::uint8_t colour = 0;
        pattern4::DirPack oldPack = 0;
    };
    static constexpr int kCellLogCapacity = 8192;
    static constexpr int kMaxCellChangesPerMove = 4 * 11 * 2;

    struct EvalUndo {
        PatternCounts prevTotalBlack{};
        PatternCounts prevTotalWhite{};
        std::array<pattern4::CellCounts, 2> prevCells{};
        std::array<std::uint8_t, 4> lineIds{};
        std::array<PackedCounts, 4> oldBlack{};
        std::array<PackedCounts, 4> oldWhite{};
        std::uint16_t cellLogStart = 0;
        std::uint8_t lineCount = 0;
        bool cellLogged = false;
    };

    void updateLine(const Board& board, int lineId) noexcept;
    void updateLinesThrough(const Board& board, Move m) noexcept;

    // Recomputes direction `dir` of cell `cell` from its 11-cell window and adjusts the counts.
    void updateCellDir(int cell, int dir, std::uint64_t w11, bool log, int mover) noexcept;
    // Refreshes every cell whose window contains `m` (<= 4 lines * 11 cells).
    void updateCellsAround(const Board& board, Move m, bool log, int mover) noexcept;
    // Line counts folded with the cell tables (see PatternEvaluator::applyCellThreats).
    PatternCounts effectiveCounts(Stone colour) const noexcept;

    RuleConfig config_{};
    bool blackForbidOverline_ = true;
    bool whiteForbidOverline_ = false;
    std::array<const pattern4::LineLut*, 2> lineLut_{};       // [black, white]
    std::array<const pattern4::CellGradeLut*, 2> gradeLut_{};  // [black, white]

    // Per-cell threat tables (pattern4), index 0 = black, 1 = white: 3-bit threat code per
    // direction for every empty cell, plus the number of cells per Grade.
    std::array<std::array<pattern4::DirPack, Board::kCellCount>, 2> cellPack_{};
    std::array<pattern4::CellCounts, 2> cellCounts_{};
    std::array<CellUndoEntry, kCellLogCapacity> cellLog_{};
    int cellLogTop_ = 0;

    std::array<PackedCounts, kLineCount> lineBlack_{};
    std::array<PackedCounts, kLineCount> lineWhite_{};
    PatternCounts totalBlack_{};
    PatternCounts totalWhite_{};
    int blackCenter_ = 0;
    int whiteCenter_ = 0;

    std::array<EvalUndo, kMaxUndoDepth> undoStack_{};
    int undoTop_ = 0;
    std::array<PatternCacheSlot, kPatternCacheSize> patternCache_{};
};

}  // namespace omok
