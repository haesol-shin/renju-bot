#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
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
    static constexpr int kBitlinePad = 5;  // 5 wall cells (0b11) on each end of every bitline
    static constexpr int kDiagCount = 2 * kSize - 1;  // 29 diagonals

    Board();

    bool makeMove(Move m, Stone s);
    bool unmakeMove();
    void clear();

    Stone at(int r, int c) const noexcept {
        if (!isInBounds(r, c)) {
            return Stone::Empty;
        }
        return grid_[static_cast<std::size_t>(indexOf(r, c))];
    }
    Stone at(Move m) const noexcept { return at(m.r, m.c); }

    Stone atUnchecked(int r, int c) const noexcept {
        return grid_[static_cast<std::size_t>(indexOf(r, c))];
    }

    bool isEmpty(int r, int c) const noexcept {
        return isInBounds(r, c) && grid_[static_cast<std::size_t>(indexOf(r, c))] == Stone::Empty;
    }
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

    // 4-direction 2-bit bitlines (00=Empty, 01=Black, 10=White, 11=Wall), padded by 5 wall cells
    // on both ends. Shifting by (pos * 2) places cells [-5..+5] around (r, c) in bits [0..21].
    std::uint64_t window11(int r, int c, int dir) const noexcept {
        switch (dir) {
            case 0:  // Horizontal (0, 1)
                return rowBits_[static_cast<std::size_t>(r)] >> (c * 2);
            case 1:  // Vertical (1, 0)
                return colBits_[static_cast<std::size_t>(c)] >> (r * 2);
            case 2: {  // Main diag (1, 1)
                const int id = c - r + (kSize - 1);
                const int pos = std::min(r, c);
                return diag1Bits_[static_cast<std::size_t>(id)] >> (pos * 2);
            }
            default: {  // Anti diag (1, -1)
                const int id = r + c;
                const int pos = std::min(r, (kSize - 1) - c);
                return diag2Bits_[static_cast<std::size_t>(id)] >> (pos * 2);
            }
        }
    }

    std::uint64_t rowBits(int r) const noexcept { return rowBits_[static_cast<std::size_t>(r)]; }
    std::uint64_t colBits(int c) const noexcept { return colBits_[static_cast<std::size_t>(c)]; }
    std::uint64_t diag1Bits(int id) const noexcept {
        return diag1Bits_[static_cast<std::size_t>(id)];
    }
    std::uint64_t diag2Bits(int id) const noexcept {
        return diag2Bits_[static_cast<std::size_t>(id)];
    }

    // Incremental 15-bit row bitmasks for O(1) candidate iteration via std::countr_zero.
    std::uint16_t emptyRowMask(int r) const noexcept {
        return emptyRowMask_[static_cast<std::size_t>(r)];
    }
    std::uint16_t adjBlackRowMask(int r) const noexcept {
        return adjBlackRowMask_[static_cast<std::size_t>(r)];
    }
    std::uint16_t adjWhiteRowMask(int r) const noexcept {
        return adjWhiteRowMask_[static_cast<std::size_t>(r)];
    }
    std::uint16_t adjRowMask(Stone s, int r) const noexcept {
        return (s == Stone::Black) ? adjBlackRowMask_[static_cast<std::size_t>(r)]
                                   : adjWhiteRowMask_[static_cast<std::size_t>(r)];
    }
    std::uint16_t dist2RowMask(int r) const noexcept {
        return dist2RowMask_[static_cast<std::size_t>(r)];
    }

private:
    static constexpr int indexOf(int r, int c) noexcept { return r * kSize + c; }
    static std::uint64_t zobristCellKey(int r, int c, Stone s) noexcept;
    static std::uint64_t zobristSideKey(Stone s) noexcept;

    void initBitlines() noexcept;
    void setBitlineCell(int r, int c, std::uint64_t code) noexcept;
    void updateProximity(int r, int c, Stone s, int delta) noexcept;

    std::array<Stone, kCellCount> grid_{};
    std::vector<MoveRecord> history_;
    std::uint64_t hash_ = 0;

    std::array<std::uint64_t, kSize> rowBits_{};
    std::array<std::uint64_t, kSize> colBits_{};
    std::array<std::uint64_t, kDiagCount> diag1Bits_{};
    std::array<std::uint64_t, kDiagCount> diag2Bits_{};

    std::array<std::uint8_t, kCellCount> adjBlack_{};
    std::array<std::uint8_t, kCellCount> adjWhite_{};
    std::array<std::uint8_t, kCellCount> dist2_{};
    std::array<std::uint16_t, kSize> emptyRowMask_{};
    std::array<std::uint16_t, kSize> adjBlackRowMask_{};
    std::array<std::uint16_t, kSize> adjWhiteRowMask_{};
    std::array<std::uint16_t, kSize> dist2RowMask_{};
};

}  // namespace omok
