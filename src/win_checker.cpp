#include "omok/win_checker.hpp"

namespace omok {

int WinChecker::countLineLengthAssumingPlaced(const Board& board, Move m, int dr, int dc,
                                              Stone stone) noexcept {
    int count = 1;

    int r = m.r + dr;
    int c = m.c + dc;
    while (Board::isInBounds(r, c) && board.at(r, c) == stone) {
        ++count;
        r += dr;
        c += dc;
    }

    r = m.r - dr;
    c = m.c - dc;
    while (Board::isInBounds(r, c) && board.at(r, c) == stone) {
        ++count;
        r -= dr;
        c -= dc;
    }

    return count;
}

bool WinChecker::isExactFive(const Board& board, Move m, Stone stone) const noexcept {
    if (!Board::isInBounds(m) || stone == Stone::Empty || board.at(m) != stone) {
        return false;
    }
    for (const auto& [dr, dc] : kDirections) {
        if (countLineLengthAssumingPlaced(board, m, dr, dc, stone) == 5) {
            return true;
        }
    }
    return false;
}

bool WinChecker::isFiveOrMore(const Board& board, Move m, Stone stone) const noexcept {
    if (!Board::isInBounds(m) || stone == Stone::Empty || board.at(m) != stone) {
        return false;
    }
    for (const auto& [dr, dc] : kDirections) {
        if (countLineLengthAssumingPlaced(board, m, dr, dc, stone) >= 5) {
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
    if (!Board::isInBounds(m) || stone == Stone::Empty || !board.isEmpty(m)) {
        return false;
    }
    for (const auto& [dr, dc] : kDirections) {
        if (countLineLengthAssumingPlaced(board, m, dr, dc, stone) == 5) {
            return true;
        }
    }
    return false;
}

bool WinChecker::wouldMakeFiveOrMore(const Board& board, Move m, Stone stone) const noexcept {
    if (!Board::isInBounds(m) || stone == Stone::Empty || !board.isEmpty(m)) {
        return false;
    }
    for (const auto& [dr, dc] : kDirections) {
        if (countLineLengthAssumingPlaced(board, m, dr, dc, stone) >= 5) {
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
