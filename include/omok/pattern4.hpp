#pragma once

// Cell-level threat patterns ("pattern4"): for every EMPTY cell and each colour, the threat grade
// that colour would create by playing there, derived from four directional line classes.
//
//  * LineLut classifies ONE direction: the 11-cell window around an empty cell (cell offsets
//    -5..+5, 2 bits per cell as in Board::window11) with the colour's stone hypothetically
//    placed on the centre. Opponent stones and walls are equivalent for a colour's threats, so
//    the window collapses to 3^10 states and the table is only 59 049 bytes per (colour, rule).
//    Entries are computed on first use (idempotent relaxed atomics -> safe to share between
//    search threads).
//  * CellGradeLut combines the four directional threat codes into a cell Grade. For the
//    forbidden colour (Black in Renju) overline and 4-4 are exact; 3-3 needs the recursive
//    false-three analysis, so it is only FLAGGED (maybeDoubleThree) and must be verified with
//    RenjuRuleChecker by callers that need certainty.
//
// Shared by CandidateMoveGenerator (move scoring/ordering) and the pattern evaluators
// (incremental per-cell threat tables).

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "omok/board.hpp"
#include "omok/types.hpp"

namespace omok::pattern4 {

// ---- Feature toggles (compile-time; every feature can be switched off for A/B tests). -------
// Generator: score candidates through the shared line LUT (false => legacy 8-neighbour scorer).
inline constexpr bool kEnableCellGenerator = true;
// Generator: bonus for own 4-3 / white 3-3 cells.
inline constexpr bool kEnableAttackComboBonus = true;
// Generator: raise defence priority of opponent combo cells (4-3, white 3-3 / 4-4) and ignore
// opponent threats on cells the opponent cannot legally play (Renju-forbidden).
inline constexpr bool kEnableDefenseComboBonus = true;
// Generator: white double-four cells reach the open-four tier (>= 16200) so qsearch /
// provesInstantWin treat them as the proven wins they are. Default OFF: together with
// kSkipForbiddenInLazyMode it inflated fixed-depth trees ~1.5x in the game positions measured.
inline constexpr bool kEnableDoubleFourBoost = false;
// Generator (lazy-forbidden mode): drop cells that are provably forbidden for the forbidden colour.
inline constexpr bool kSkipForbiddenInLazyMode = true;
// Evaluators: maintain incremental per-cell threat tables.
inline constexpr bool kEnableCellTable = true;
// Evaluators: an "open three" counts only if some legal cell turns it into an open four
// (rejects dead threes and Black false threes). Requires kEnableCellTable.
inline constexpr bool kEnableEffectiveThree = true;
// Evaluators: number of combo cells (4-3, white 3-3 / 4-4) becomes an evaluation feature.
// Requires kEnableCellTable.
inline constexpr bool kEnableComboCellEval = true;

// One direction, after hypothetically placing the colour's stone on the centre cell.
enum class LineClass : std::uint8_t {
    None = 0,
    Block2,    // two stones that can still become a five (closed two)
    Flex2,     // two stones with room to become an open three
    Block3,    // can become a four (closed three)
    Flex3Gap,  // open three whose centre stone is NOT in a solid run (e.g. B.BC): historically a
               // "quiet" 1100 move, kept below the open-three tier of the search
    Flex3,     // can become an open four (true open three, centre in a solid run of 3+)
    Block4,    // exactly one five point
    Double4,   // two five points that are not an open four (e.g. B.BBB.B)
    Flex4,     // open four: two five points
    Five,      // five (exactly five for the forbidden colour)
    Overline,  // forbidden colour only: six or more
    kCount,
};

inline constexpr int kLineClassCount = static_cast<int>(LineClass::kCount);

// Directional potential in the generator's historical score scale.
inline constexpr std::array<int, kLineClassCount> kLinePotential = {
    0, 55, 280, 400, 1100, 2600, 4000, 8000, 18000, 100000, 0};

// 3-bit threat code kept per direction in the cell tables (classes below Flex3 are dropped).
inline constexpr std::array<std::uint8_t, kLineClassCount> kThreatCode = {0, 0, 0, 0, 1, 1,
                                                                          2, 4, 3, 5, 6};

enum class Grade : std::uint8_t {
    None = 0,
    Flex3,       // one true open three
    Block4,      // one four
    ThreeThree,  // >= 2 open threes (white: winning; black: possibly forbidden)
    FourThree,   // a four plus an open three
    FourFour,    // >= 2 fours, no open four (white only; black => Forbidden)
    Flex4,       // open four (or in-line double four)
    Five,        // immediate win
    Forbidden,   // provably illegal for the forbidden colour (overline / 4-4)
    kCount,
};

inline constexpr int kGradeCount = static_cast<int>(Grade::kCount);

using DirPack = std::uint16_t;  // 4 directions * 3-bit threat code

inline constexpr DirPack setDirCode(DirPack pack, int dir, std::uint8_t code) noexcept {
    const int shift = dir * 3;
    return static_cast<DirPack>((pack & ~(0x7U << shift)) | (static_cast<unsigned>(code) << shift));
}
inline constexpr std::uint8_t dirCode(DirPack pack, int dir) noexcept {
    return static_cast<std::uint8_t>((pack >> (dir * 3)) & 0x7U);
}

class LineLut {
public:
    // Table for `stone` (Black/White); `forbidOverline` = stone is the Renju-forbidden colour.
    static const LineLut& get(Stone stone, bool forbidOverline) noexcept;

    // `w11` = Board::window11 value (centre cell at bits 10..11 MUST be empty).
    LineClass classify(std::uint64_t w11) const noexcept {
        const std::uint64_t own = (ownCode_ == 1ULL) ? (w11 & ~(w11 >> 1U)) : ((w11 >> 1U) & ~w11);
        if ((own & kOwnBitMask) == 0ULL) {
            return LineClass::None;
        }
        return classifyKnown(w11);
    }

    // Cheap NECESSARY condition for a directional class >= Flex3 (threat code != 0): some free
    // 5-cell window through the centre holds >= 2 own stones besides it. Reads only offsets
    // -4..+4. `false` guarantees threat code 0.
    bool mayThreaten(std::uint64_t w11) const noexcept {
        const unsigned lo = static_cast<unsigned>((w11 >> 2U) & 0xFFULL);
        const unsigned hi = static_cast<unsigned>((w11 >> 12U) & 0xFFULL);
        return maybe_[static_cast<unsigned>(half4_[lo]) * 81U + half4_[hi]] != 0U;
    }

    // As classify(), skipping the "no own stone" pre-check.
    LineClass classifyKnown(std::uint64_t w11) const noexcept {
        const unsigned lo = static_cast<unsigned>(w11 & 0x3FFULL);
        const unsigned hi = static_cast<unsigned>((w11 >> 12U) & 0x3FFULL);
        const unsigned key = static_cast<unsigned>(half_[lo]) * 243U + half_[hi];
        std::uint8_t v = cls_[key].load(std::memory_order_relaxed);
        if (v == kUnset) {
            v = fill(key);
        }
        return static_cast<LineClass>(v);
    }

    // Reference classifier on an explicit window (testing / table construction).
    // cells[0..10] = offsets -5..+5: 0 empty, 1 own, 2 blocked (opponent / wall). cells[5] is
    // overwritten with the placed stone.
    static LineClass classifyCells(std::array<std::uint8_t, 11> cells, bool forbidOverline) noexcept;

private:
    static constexpr std::uint8_t kUnset = 0xFF;
    static constexpr std::uint64_t kOwnBitMask = 0x155555ULL;
    static constexpr std::size_t kStates = 243U * 243U;

    LineLut(Stone stone, bool forbidOverline) noexcept;
    std::uint8_t fill(unsigned key) const noexcept;

    std::uint64_t ownCode_ = 1ULL;
    bool forbid_ = false;
    std::array<std::uint8_t, 1024> half_{};
    std::array<std::uint8_t, 256> half4_{};
    std::array<std::uint8_t, 81 * 81> maybe_{};
    mutable std::array<std::atomic<std::uint8_t>, kStates> cls_;
};

class CellGradeLut {
public:
    static constexpr std::uint8_t kMaybeDoubleThree = 0x80U;

    // `forbidden` = the colour is the Renju-forbidden colour.
    static const CellGradeLut& get(bool forbidden) noexcept;

    // Low bits: Grade; kMaybeDoubleThree bit: black-style 3-3 must be verified by the checker.
    std::uint8_t entry(DirPack pack) const noexcept { return entries_[pack & 0xFFFU]; }

    static Grade gradeOf(std::uint8_t e) noexcept { return static_cast<Grade>(e & 0x0FU); }
    static bool maybeDoubleThree(std::uint8_t e) noexcept { return (e & kMaybeDoubleThree) != 0U; }

private:
    explicit CellGradeLut(bool forbidden) noexcept;

    std::array<std::uint8_t, 4096> entries_{};
};

// Per-colour counts of empty cells by grade (index = Grade; None is not tracked).
struct CellCounts {
    std::array<std::uint16_t, kGradeCount> n{};

    int count(Grade g) const noexcept { return static_cast<int>(n[static_cast<std::size_t>(g)]); }
    // Cells where playing creates a winning combination (4-3; non-forbidden colour: also 3-3, 4-4).
    int comboCells(bool forbiddenColour) const noexcept {
        return count(Grade::FourThree) +
               (forbiddenColour ? 0 : count(Grade::ThreeThree) + count(Grade::FourFour));
    }
    bool operator==(const CellCounts&) const noexcept = default;
};

// Threat codes of the empty cell (r, c) for the LUT's colour (0 when fewer than two own stones
// share a window with the cell, which cannot create any three or better).
inline DirPack packCell(const Board& board, int r, int c, const LineLut& lut) noexcept {
    DirPack pack = 0;
    for (int d = 0; d < 4; ++d) {
        const std::uint64_t w = board.window11(r, c, d);
        if (lut.mayThreaten(w)) {
            pack = setDirCode(pack, d, kThreatCode[static_cast<std::size_t>(lut.classifyKnown(w))]);
        }
    }
    return pack;
}

// Grade of an empty cell for `stone`; `forbidden` = stone is the forbidden colour.
Grade gradeOfCell(const Board& board, Move m, Stone stone, bool forbidden) noexcept;

// Full-board recomputation of both colours' cell counts (reference for the incremental tables).
void countCells(const Board& board, bool blackForbidden, bool whiteForbidden, CellCounts& black,
                CellCounts& white) noexcept;

}  // namespace omok::pattern4
