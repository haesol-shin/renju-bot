#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "omok/board.hpp"
#include "omok/pattern4.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/types.hpp"
#include "omok/win_checker.hpp"

namespace omok {

enum class TacticalStatus : std::uint8_t {
    Normal = 0,
    ImmediateWin = 1,
    OpponentUnstoppable = 2,
    ForcedDefense = 3,
};

class CandidateMoveGenerator {
public:
    CandidateMoveGenerator(const WinChecker& winChecker,
                           const RenjuRuleChecker& renjuChecker) noexcept
        : winChecker_(winChecker), renjuChecker_(renjuChecker) {}

    // Implements the multi-stage candidate generation & fallback chain:
    // 1. Empty board -> (7, 7)
    // 2. Immediate win -> {winningMove}
    // 3. Must-defend opponent 4 (filtered by legality) -> D_legal if non-empty
    // 4. Radius-2 empty cells (filtered by legality), heuristically ordered
    // 5. Full-board empty cells (filtered by legality), heuristically ordered
    // 6. Extreme fallback (if all empty cells are forbidden) -> {firstEmpty}
    std::vector<Move> generate(const Board& board, Stone sideToMove) const;

    // Zero-allocation candidate generator for internal search nodes.
    // When `lazyForbiddenCheck` is true, radius-2 moves are NOT pre-filtered by
    // RenjuRuleChecker::isForbidden; callers MUST verify legality before playing each move.
    TacticalStatus generateForSearch(const Board& board, Stone sideToMove,
                                     std::array<ScoredMove, kBoardCells>& outMoves, int& outCount,
                                     bool lazyForbiddenCheck) const noexcept;

    int heuristicMoveScore(const Board& board, Move m, Stone sideToMove) const noexcept;

private:
    // Per-side-to-move LUT handles (fetched once per generation call).
    struct Pattern4Context {
        const pattern4::LineLut* own = nullptr;
        const pattern4::LineLut* opp = nullptr;
        const pattern4::CellGradeLut* ownGrade = nullptr;
        const pattern4::CellGradeLut* oppGrade = nullptr;
        bool ownForbidden = false;
        bool oppForbidden = false;
        Stone side = Stone::Empty;
    };

    Pattern4Context makeContext(Stone sideToMove) const noexcept;

    // Pattern4 move score (historical scale). `illegal` is set when the move is provably forbidden
    // for the forbidden colour (overline, 4-4, verified 3-3). `legalityKnown` = the caller already
    // ran RenjuRuleChecker on the move, so 3-3 candidates need no extra verification.
    int scoreCell(const Board& board, int r, int c, const Pattern4Context& ctx, bool legalityKnown,
                  bool& illegal) const noexcept;

    static int evaluateDirectionalPotential(const Board& board, Move m, Stone stone,
                                            bool forbidOverline) noexcept;

    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;
};

}  // namespace omok
