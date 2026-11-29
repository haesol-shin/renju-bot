#include "omok/win_checker.hpp"

#include <cstdint>

namespace omok {

namespace {

inline int countRunInWindow11(std::uint64_t w11, std::uint64_t sc) noexcept {
    int count = 1;
    // Positive side: offsets +1..+5 at bits 12, 14, 16, 18, 20
    std::uint64_t pos = w11 >> 12U;
    while ((pos & 0x3ULL) == sc && count < 6) {
        ++count;
        pos >>= 2U;
    }
    // Negative side: offsets -1..-5 at bits 8, 6, 4, 2, 0
    int shift = 8;
    while (shift >= 0 && ((w11 >> shift) & 0x3ULL) == sc && count < 6) {
        ++count;
        shift -= 2;
    }
    return count;
}

}  // namespace

int WinChecker::countLineLengthAssumingPlaced(const Board& board, Move m, int dr, int dc,
                                              Stone stone) noexcept {
    int count = 1;

    int r = m.r + dr;
    int c = m.c + dc;
    while (Board::isInBounds(r, c) && board.atUnchecked(r, c) == stone) {
        ++count;
        r += dr;
        c += dc;
    }

    r = m.r - dr;
    c = m.c - dc;
    while (Board::isInBounds(r, c) && board.atUnchecked(r, c) == stone) {
        ++count;
        r -= dr;
        c -= dc;
    }

    return count;
}

bool WinChecker::isExactFive(const Board& board, Move m, Stone stone) const noexcept {
    if (!Board::isInBounds(m) || stone == Stone::Empty || board.atUnchecked(m.r, m.c) != stone) {
        return false;
    }
    const std::uint64_t sc = static_cast<std::uint64_t>(stone);
    for (int dir = 0; dir < 4; ++dir) {
        if (countRunInWindow11(board.window11(m.r, m.c, dir), sc) == 5) {
            return true;
        }
    }
    return false;
}

bool WinChecker::isFiveOrMore(const Board& board, Move m, Stone stone) const noexcept {
    if (!Board::isInBounds(m) || stone == Stone::Empty || board.atUnchecked(m.r, m.c) != stone) {
        return false;
    }
    const std::uint64_t sc = static_cast<std::uint64_t>(stone);
    for (int dir = 0; dir < 4; ++dir) {
        if (countRunInWindow11(board.window11(m.r, m.c, dir), sc) >= 5) {
            return true;
        }
    }
    return false;
}

bool WinChecker::checkWin(const Board& board, Move lastMove, Stone stone) const noexcept {
    if (stone == Stone::Empty) {
        return false;
    }
    if (stone == config_.forbiddenStone) {
        // Forbidden stone (Black): exact 5 on any axis wins (5-in-a-row priority over overline).
        return isExactFive(board, lastMove, stone);
    }
    // Non-forbidden stone (White): 5 or more in a row wins.
    return isFiveOrMore(board, lastMove, stone);
}

bool WinChecker::wouldMakeExactFive(const Board& board, Move m, Stone stone) const noexcept {
    if (!Board::isInBounds(m) || stone == Stone::Empty ||
        board.atUnchecked(m.r, m.c) != Stone::Empty) {
        return false;
    }
    const std::uint64_t sc = static_cast<std::uint64_t>(stone);
    for (int dir = 0; dir < 4; ++dir) {
        if (countRunInWindow11(board.window11(m.r, m.c, dir), sc) == 5) {
            return true;
        }
    }
    return false;
}

bool WinChecker::wouldMakeFiveOrMore(const Board& board, Move m, Stone stone) const noexcept {
    if (!Board::isInBounds(m) || stone == Stone::Empty ||
        board.atUnchecked(m.r, m.c) != Stone::Empty) {
        return false;
    }
    const std::uint64_t sc = static_cast<std::uint64_t>(stone);
    for (int dir = 0; dir < 4; ++dir) {
        if (countRunInWindow11(board.window11(m.r, m.c, dir), sc) >= 5) {
            return true;
        }
    }
    return false;
}

bool WinChecker::wouldWin(const Board& board, Move m, Stone stone) const noexcept {
    if (stone == Stone::Empty) {
        return false;
    }
    if (stone == config_.forbiddenStone) {
        return wouldMakeExactFive(board, m, stone);
    }
    return wouldMakeFiveOrMore(board, m, stone);
}

}  // namespace omok
