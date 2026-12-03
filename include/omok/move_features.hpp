#pragma once

// Diagnosis-only description of one candidate move: what it builds for the mover, what it
// takes away from the opponent, and how it relates to the last two moves. Never used by search.

#include <array>

#include "omok/board.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/types.hpp"

namespace omok {

// Threat counts in one direction (or summed over the four directions).
struct ThreatCounts {
    int five = 0;
    int flex4 = 0;
    int block4 = 0;  // Includes a split double four (two five points that are not an open four).
    int flex3 = 0;   // Open three, solid or with a gap.
    int block3 = 0;
    int flex2 = 0;
    int overline = 0;  // Forbidden colour only.

    int fours() const noexcept { return flex4 + block4; }
};

struct MoveFeatures {
    bool valid = false;  // False when the cell is off the board or occupied.
    std::array<ThreatCounts, 4> own{};      // Per direction, kDirections order.
    std::array<ThreatCounts, 4> removed{};  // What the opponent would build on this cell.
    ThreatCounts ownTotal{};
    ThreatCounts removedTotal{};
    bool fourThree = false;
    bool threeThree = false;
    bool fourFour = false;
    ForbiddenType forbidden = ForbiddenType::None;  // Only ever set for the forbidden colour.
    bool opponentForbiddenHere = false;  // Opponent could not legally play this cell.
    int distLast1 = -1;  // Chebyshev distance to the most recent stone, -1 when absent.
    int distLast2 = -1;  // ... and to the one before it.
};

// Features of `side` playing the empty cell `m` on `board`.
MoveFeatures describeMove(const Board& board, const RenjuRuleChecker& rules, Stone side, Move m);

}  // namespace omok
