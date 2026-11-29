#include "omok/board.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace omok {

namespace {

constexpr std::uint64_t splitMix64Next(std::uint64_t& state) noexcept {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

struct ZobristTables {
    std::array<std::array<std::uint64_t, 2>, Board::kCellCount> cells{};
    std::array<std::uint64_t, 2> sides{};
};

ZobristTables buildZobristTables() noexcept {
    ZobristTables tables{};
    std::uint64_t seed = 0x517CC1B727220A95ULL;
    for (std::size_t idx = 0; idx < static_cast<std::size_t>(Board::kCellCount); ++idx) {
        for (std::size_t color = 0; color < 2; ++color) {
            std::uint64_t key = splitMix64Next(seed);
            if (key == 0) {
                key = splitMix64Next(seed);
            }
            tables.cells[idx][color] = key;
        }
    }
    for (std::size_t color = 0; color < 2; ++color) {
        std::uint64_t key = splitMix64Next(seed);
        if (key == 0) {
            key = splitMix64Next(seed);
        }
        tables.sides[color] = key;
    }
    return tables;
}

const ZobristTables& zobristTables() noexcept {
    static const ZobristTables kTables = buildZobristTables();
    return kTables;
}

}  // namespace

Board::Board() {
    grid_.fill(Stone::Empty);
    history_.reserve(static_cast<std::size_t>(kCellCount));
}

bool Board::makeMove(Move m, Stone s) {
    if (!isInBounds(m) || s == Stone::Empty) {
        return false;
    }
    const std::size_t idx = static_cast<std::size_t>(indexOf(m.r, m.c));
    if (grid_[idx] != Stone::Empty) {
        return false;
    }
    grid_[idx] = s;
    hash_ ^= zobristCellKey(m.r, m.c, s);
    history_.push_back(MoveRecord{m, s});
    return true;
}

bool Board::unmakeMove() {
    if (history_.empty()) {
        return false;
    }
    const MoveRecord last = history_.back();
    history_.pop_back();
    const std::size_t idx = static_cast<std::size_t>(indexOf(last.move.r, last.move.c));
    grid_[idx] = Stone::Empty;
    hash_ ^= zobristCellKey(last.move.r, last.move.c, last.stone);
    return true;
}

void Board::clear() {
    grid_.fill(Stone::Empty);
    history_.clear();
    hash_ = 0;
}

Stone Board::at(int r, int c) const noexcept {
    if (!isInBounds(r, c)) {
        return Stone::Empty;
    }
    return grid_[static_cast<std::size_t>(indexOf(r, c))];
}

bool Board::isEmpty(int r, int c) const noexcept {
    return isInBounds(r, c) && grid_[static_cast<std::size_t>(indexOf(r, c))] == Stone::Empty;
}

std::uint64_t Board::hashForSide(Stone sideToMove) const noexcept {
    return hash_ ^ zobristSideKey(sideToMove);
}

std::uint64_t Board::zobristCellKey(int r, int c, Stone s) noexcept {
    if (!isInBounds(r, c) || s == Stone::Empty) {
        return 0;
    }
    const std::size_t idx = static_cast<std::size_t>(indexOf(r, c));
    const std::size_t colorIdx = (s == Stone::Black) ? 0U : 1U;
    return zobristTables().cells[idx][colorIdx];
}

std::uint64_t Board::zobristSideKey(Stone s) noexcept {
    if (s == Stone::Empty) {
        return 0;
    }
    const std::size_t colorIdx = (s == Stone::Black) ? 0U : 1U;
    return zobristTables().sides[colorIdx];
}

}  // namespace omok
