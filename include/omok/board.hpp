#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "omok/types.hpp"

namespace omok {

struct MoveRecord {
    Move move{};
    Stone stone = Stone::Empty;
};

class Board {
public:
    static constexpr int kSize = kBoardSize;
    static constexpr int kCellCount = kBoardCells;

    Board();

    bool makeMove(Move m, Stone s);
    bool unmakeMove();
    void clear();

    Stone at(int r, int c) const noexcept;
    Stone at(Move m) const noexcept { return at(m.r, m.c); }

    bool isEmpty(int r, int c) const noexcept;
    bool isEmpty(Move m) const noexcept { return isEmpty(m.r, m.c); }

    static constexpr bool isInBounds(int r, int c) noexcept {
        return r >= 0 && r < kSize && c >= 0 && c < kSize;
    }

    static constexpr bool isInBounds(Move m) noexcept {
        return isInBounds(m.r, m.c);
    }

    int moveCount() const noexcept { return static_cast<int>(history_.size()); }
    bool isFull() const noexcept { return moveCount() >= kCellCount; }
    const std::array<Stone, kCellCount>& grid() const noexcept { return grid_; }
    const std::vector<MoveRecord>& history() const noexcept { return history_; }

    std::uint64_t zobristHash() const noexcept { return hash_; }
    std::uint64_t hashForSide(Stone sideToMove) const noexcept;

private:
    static int indexOf(int r, int c) noexcept { return r * kSize + c; }
    static std::uint64_t zobristCellKey(int r, int c, Stone s) noexcept;
    static std::uint64_t zobristSideKey(Stone s) noexcept;

    std::array<Stone, kCellCount> grid_{};
    std::vector<MoveRecord> history_;
    std::uint64_t hash_ = 0;
};

}  // namespace omok
