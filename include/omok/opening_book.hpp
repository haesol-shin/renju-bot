#pragma once

#include <array>
#include <span>

#include "omok/board.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/types.hpp"

namespace omok {

// SRP opening book (EXP-009c): maps a short move history to a book reply.
//  - Plies 0..1 use classical rules (tengen, then diagonal / toward-centre reply).
//  - Plies 2..kMaxBookMoves-1 use a table of lines from external opening theory (RIF/RenjuNet
//    patterns, ljrenju KtG tables; sources are listed in opening_book.cpp) plus a few lines
//    verified offline with the engine's own long-think search. No ML.
// All lookups are D4-symmetric: the history is matched under the 8 symmetries of the board
// around the centre (7, 7) and the reply is mapped back, so every symmetric image of a book
// line is answered identically. Replies are legality-checked (bounds, empty, renju-forbidden).
class OpeningBook {
public:
    static constexpr int kCenter = kBoardSize / 2;  // (7, 7)
    static constexpr int kSymmetryCount = 8;        // 4 rotations x 2 reflections
    static constexpr int kMaxBookMoves = 7;         // book answers when moveCount() < 7 (plies 1..7)

    // One book line: `history` (first `len` entries, Black first) -> `reply`.
    struct Line {
        int len = 0;
        std::array<Move, kMaxBookMoves - 1> history{};
        Move reply = kInvalidMove;
    };
    // All table lines (plies 2..kMaxBookMoves). For tests / tooling.
    static std::span<const Line> lines() noexcept;

    // D4 transform `t` (0..7) of `m` around the board centre. t = rot + 4 * reflect.
    static Move transform(Move m, int t) noexcept;
    // Inverse of transform(., t).
    static Move inverseTransform(Move m, int t) noexcept;

    // Raw book answer for the current position (kInvalidMove if none). Legality NOT verified.
    Move lookup(const Board& board) const noexcept;

    // Book answer verified legal for `sideToMove`; kInvalidMove if no book move applies.
    Move choose(const Board& board, Stone sideToMove,
                const RenjuRuleChecker& renjuChecker) const noexcept;
};

}  // namespace omok
