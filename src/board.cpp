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

constexpr std::uint64_t makeEmptyPaddedLine(int len) noexcept {
    // 5 wall cells (0b11) at bits 0..9, `len` empty cells (0b00), 5 wall cells (0b11) after.
    constexpr std::uint64_t kWall5 = 0x3FFULL;  // 10 bits of 1s (5 cells * 2 bits)
    const int rightShift = (Board::kBitlinePad + len) * 2;
    return kWall5 | (kWall5 << rightShift);
}

constexpr std::uint16_t kFullRowMask = static_cast<std::uint16_t>((1U << Board::kSize) - 1U);

}  // namespace

Board::Board() {
    history_.reserve(static_cast<std::size_t>(kCellCount));
    clear();
}

void Board::initBitlines() noexcept {
    const std::uint64_t fullLine = makeEmptyPaddedLine(kSize);
    rowBits_.fill(fullLine);
    colBits_.fill(fullLine);

    for (int id = 0; id < kDiagCount; ++id) {
        const int diff = id - (kSize - 1);
        const int len1 = kSize - (diff >= 0 ? diff : -diff);
        diag1Bits_[static_cast<std::size_t>(id)] = makeEmptyPaddedLine(len1);

        const int len2 = (id < kSize) ? (id + 1) : (2 * kSize - 1 - id);
        diag2Bits_[static_cast<std::size_t>(id)] = makeEmptyPaddedLine(len2);
    }
}

void Board::setBitlineCell(int r, int c, std::uint64_t code) noexcept {
    const int s0 = (c + kBitlinePad) * 2;
    rowBits_[static_cast<std::size_t>(r)] =
        (rowBits_[static_cast<std::size_t>(r)] & ~(3ULL << s0)) | (code << s0);

    const int s1 = (r + kBitlinePad) * 2;
    colBits_[static_cast<std::size_t>(c)] =
        (colBits_[static_cast<std::size_t>(c)] & ~(3ULL << s1)) | (code << s1);

    const int id1 = c - r + (kSize - 1);
    const int s2 = (std::min(r, c) + kBitlinePad) * 2;
    diag1Bits_[static_cast<std::size_t>(id1)] =
        (diag1Bits_[static_cast<std::size_t>(id1)] & ~(3ULL << s2)) | (code << s2);

    const int id2 = r + c;
    const int s3 = (std::min(r, (kSize - 1) - c) + kBitlinePad) * 2;
    diag2Bits_[static_cast<std::size_t>(id2)] =
        (diag2Bits_[static_cast<std::size_t>(id2)] & ~(3ULL << s3)) | (code << s3);
}

void Board::updateProximity(int r, int c, Stone s, int delta) noexcept {
    const int r2Min = std::max(0, r - 2);
    const int r2Max = std::min(kSize - 1, r + 2);
    const int c2Min = std::max(0, c - 2);
    const int c2Max = std::min(kSize - 1, c + 2);

    if (delta > 0) {
        for (int nr = r2Min; nr <= r2Max; ++nr) {
            const int rowBase = nr * kSize;
            std::uint16_t rowMask = dist2RowMask_[static_cast<std::size_t>(nr)];
            for (int nc = c2Min; nc <= c2Max; ++nc) {
                const std::size_t idx = static_cast<std::size_t>(rowBase + nc);
                if (dist2_[idx]++ == 0U) {
                    rowMask = static_cast<std::uint16_t>(rowMask | (1U << nc));
                }
            }
            dist2RowMask_[static_cast<std::size_t>(nr)] = rowMask;
        }
    } else {
        for (int nr = r2Min; nr <= r2Max; ++nr) {
            const int rowBase = nr * kSize;
            std::uint16_t rowMask = dist2RowMask_[static_cast<std::size_t>(nr)];
            for (int nc = c2Min; nc <= c2Max; ++nc) {
                const std::size_t idx = static_cast<std::size_t>(rowBase + nc);
                if (--dist2_[idx] == 0U) {
                    rowMask = static_cast<std::uint16_t>(rowMask & ~(1U << nc));
                }
            }
            dist2RowMask_[static_cast<std::size_t>(nr)] = rowMask;
        }
    }

    const int r1Min = std::max(0, r - 1);
    const int r1Max = std::min(kSize - 1, r + 1);
    const int c1Min = std::max(0, c - 1);
    const int c1Max = std::min(kSize - 1, c + 1);

    auto& adjArr = (s == Stone::Black) ? adjBlack_ : adjWhite_;
    auto& adjMasks = (s == Stone::Black) ? adjBlackRowMask_ : adjWhiteRowMask_;

    if (delta > 0) {
        for (int nr = r1Min; nr <= r1Max; ++nr) {
            const int rowBase = nr * kSize;
            std::uint16_t rowMask = adjMasks[static_cast<std::size_t>(nr)];
            for (int nc = c1Min; nc <= c1Max; ++nc) {
                const std::size_t idx = static_cast<std::size_t>(rowBase + nc);
                if (adjArr[idx]++ == 0U) {
                    rowMask = static_cast<std::uint16_t>(rowMask | (1U << nc));
                }
            }
            adjMasks[static_cast<std::size_t>(nr)] = rowMask;
        }
    } else {
        for (int nr = r1Min; nr <= r1Max; ++nr) {
            const int rowBase = nr * kSize;
            std::uint16_t rowMask = adjMasks[static_cast<std::size_t>(nr)];
            for (int nc = c1Min; nc <= c1Max; ++nc) {
                const std::size_t idx = static_cast<std::size_t>(rowBase + nc);
                if (--adjArr[idx] == 0U) {
                    rowMask = static_cast<std::uint16_t>(rowMask & ~(1U << nc));
                }
            }
            adjMasks[static_cast<std::size_t>(nr)] = rowMask;
        }
    }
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
    setBitlineCell(m.r, m.c, static_cast<std::uint64_t>(s));
    emptyRowMask_[static_cast<std::size_t>(m.r)] = static_cast<std::uint16_t>(
        emptyRowMask_[static_cast<std::size_t>(m.r)] & ~(1U << m.c));
    updateProximity(m.r, m.c, s, +1);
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
    setBitlineCell(last.move.r, last.move.c, 0ULL);
    emptyRowMask_[static_cast<std::size_t>(last.move.r)] = static_cast<std::uint16_t>(
        emptyRowMask_[static_cast<std::size_t>(last.move.r)] | (1U << last.move.c));
    updateProximity(last.move.r, last.move.c, last.stone, -1);
    return true;
}

void Board::clear() {
    grid_.fill(Stone::Empty);
    history_.clear();
    hash_ = 0;
    initBitlines();
    adjBlack_.fill(0U);
    adjWhite_.fill(0U);
    dist2_.fill(0U);
    emptyRowMask_.fill(kFullRowMask);
    adjBlackRowMask_.fill(0U);
    adjWhiteRowMask_.fill(0U);
    dist2RowMask_.fill(0U);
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
