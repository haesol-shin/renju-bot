#include "omok/opening_book.hpp"

#include <array>
#include <cstddef>

namespace omok {

namespace {

constexpr int kMaxLineLen = OpeningBook::kMaxBookMoves - 1;  // history length of table keys

struct BookLine {
    int len;
    std::array<Move, kMaxLineLen> history;
    Move reply;
};

// Lines verified offline with the engine's long-think search (10~15 s per move, two runs
// that must agree). Coordinates are (row, col); any D4 image of a line matches.
// See docs/experiments/007-exp009-search-hw-book.md for the verification log.
constexpr std::array<BookLine, 2> kBookLines = {{
    // 3rd move (Black) after tengen + indirect (diagonal) White reply.
    {2, {Move{7, 7}, Move{6, 6}}, Move{7, 5}},
    // 3rd move (Black) after tengen + direct (orthogonal) White reply.
    {2, {Move{7, 7}, Move{7, 8}}, Move{9, 8}},
}};

}  // namespace

Move OpeningBook::transform(Move m, int t) noexcept {
    int dr = m.r - kCenter;
    int dc = m.c - kCenter;
    if ((t & 4) != 0) {
        dc = -dc;  // reflect first
    }
    for (int i = 0; i < (t & 3); ++i) {
        const int nr = dc;  // rotate 90 degrees: (dr, dc) -> (dc, -dr)
        const int nc = -dr;
        dr = nr;
        dc = nc;
    }
    return Move{kCenter + dr, kCenter + dc};
}

Move OpeningBook::inverseTransform(Move m, int t) noexcept {
    // D4 acts freely on a point with 0 != |dr| != |dc| != 0, so this probe identifies the
    // unique inverse symmetry u of t.
    const Move probe{kCenter + 1, kCenter + 3};
    const Move image = transform(probe, t);
    for (int u = 0; u < kSymmetryCount; ++u) {
        if (transform(image, u) == probe) {
            return transform(m, u);
        }
    }
    return m;
}

Move OpeningBook::lookup(const Board& board) const noexcept {
    const int count = board.moveCount();
    if (count >= kMaxBookMoves) {
        return kInvalidMove;
    }

    if (count == 0) {
        return Move{kCenter, kCenter};
    }

    const auto& history = board.history();

    if (count == 1) {
        const Move first = history.front().move;
        // Classical strong indirect (diagonal) Renju response to tengen.
        if (first == Move{kCenter, kCenter}) {
            return Move{kCenter - 1, kCenter - 1};
        }
        // Against an off-center opening, step diagonally adjacent toward the centre.
        const int dr = (first.r <= kCenter) ? 1 : -1;
        const int dc = (first.c <= kCenter) ? 1 : -1;
        return Move{first.r + dr, first.c + dc};
    }

    // Table lines assume standard Black-first alternating history.
    for (int i = 0; i < count; ++i) {
        const Stone expected = (i % 2 == 0) ? Stone::Black : Stone::White;
        if (history[static_cast<std::size_t>(i)].stone != expected) {
            return kInvalidMove;
        }
    }

    // Table lines: match the history under each D4 image, answer through the inverse image.
    for (const BookLine& line : kBookLines) {
        if (line.len != count) {
            continue;
        }
        for (int t = 0; t < kSymmetryCount; ++t) {
            bool match = true;
            for (int i = 0; i < count; ++i) {
                if (transform(history[static_cast<std::size_t>(i)].move, t) !=
                    line.history[static_cast<std::size_t>(i)]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return inverseTransform(line.reply, t);
            }
        }
    }
    return kInvalidMove;
}

Move OpeningBook::choose(const Board& board, Stone sideToMove,
                         const RenjuRuleChecker& renjuChecker) const noexcept {
    const Move m = lookup(board);
    if (m.isValid() && board.isEmpty(m) && !renjuChecker.isForbidden(board, m, sideToMove)) {
        return m;
    }
    // Fallback for off-center openings whose diagonal reply is unavailable: take the centre.
    if (board.moveCount() == 1) {
        const Move centre{kCenter, kCenter};
        if (board.isEmpty(centre) && !renjuChecker.isForbidden(board, centre, sideToMove)) {
            return centre;
        }
    }
    return kInvalidMove;
}

}  // namespace omok
