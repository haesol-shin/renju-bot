#include "omok/incremental_evaluator.hpp"

#include <array>
#include <cstddef>

namespace omok {

namespace {

struct LineDesc {
    int startR = 0;
    int startC = 0;
    int dr = 0;
    int dc = 0;
    int len = 0;
};

constexpr std::array<LineDesc, IncrementalPatternEvaluator::kLineCount> buildLineTable() noexcept {
    std::array<LineDesc, IncrementalPatternEvaluator::kLineCount> lines{};
    int id = 0;

    // 0..14: Horizontal rows
    for (int r = 0; r < Board::kSize; ++r) {
        lines[static_cast<std::size_t>(id++)] = LineDesc{r, 0, 0, 1, Board::kSize};
    }

    // 15..29: Vertical columns
    for (int c = 0; c < Board::kSize; ++c) {
        lines[static_cast<std::size_t>(id++)] = LineDesc{0, c, 1, 0, Board::kSize};
    }

    // 30..50: Main diagonals (\), diff = c - r in [-10..+10]
    for (int diff = -10; diff <= 10; ++diff) {
        if (diff >= 0) {
            lines[static_cast<std::size_t>(id++)] = LineDesc{0, diff, 1, 1, Board::kSize - diff};
        } else {
            lines[static_cast<std::size_t>(id++)] = LineDesc{-diff, 0, 1, 1, Board::kSize + diff};
        }
    }

    // 51..71: Anti-diagonals (/), sum = r + c in [4..24]
    for (int sum = 4; sum <= 24; ++sum) {
        if (sum < Board::kSize) {
            lines[static_cast<std::size_t>(id++)] = LineDesc{0, sum, 1, -1, sum + 1};
        } else {
            const int startR = sum - (Board::kSize - 1);
            lines[static_cast<std::size_t>(id++)] =
                LineDesc{startR, Board::kSize - 1, 1, -1, Board::kSize - startR};
        }
    }

    return lines;
}

inline constexpr auto kLines = buildLineTable();

}  // namespace

IncrementalPatternEvaluator::PackedCounts IncrementalPatternEvaluator::packCounts(
    const PatternCounts& c) noexcept {
    return PackedCounts{
        static_cast<std::uint8_t>(c.five),       static_cast<std::uint8_t>(c.openFour),
        static_cast<std::uint8_t>(c.closedFour), static_cast<std::uint8_t>(c.openThree),
        static_cast<std::uint8_t>(c.closedThree), static_cast<std::uint8_t>(c.openTwo),
        static_cast<std::uint8_t>(c.closedTwo),  0U,
    };
}

void IncrementalPatternEvaluator::addPacked(PatternCounts& total, const PackedCounts& p) noexcept {
    total.five += static_cast<int>(p.five);
    total.openFour += static_cast<int>(p.openFour);
    total.closedFour += static_cast<int>(p.closedFour);
    total.openThree += static_cast<int>(p.openThree);
    total.closedThree += static_cast<int>(p.closedThree);
    total.openTwo += static_cast<int>(p.openTwo);
    total.closedTwo += static_cast<int>(p.closedTwo);
}

IncrementalPatternEvaluator::IncrementalPatternEvaluator(RuleConfig config) noexcept
    : config_(config),
      blackForbidOverline_(Stone::Black == config.forbiddenStone),
      whiteForbidOverline_(Stone::White == config.forbiddenStone),
      lineLut_{&pattern4::LineLut::get(Stone::Black, blackForbidOverline_),
               &pattern4::LineLut::get(Stone::White, whiteForbidOverline_)},
      gradeLut_{&pattern4::CellGradeLut::get(blackForbidOverline_),
                &pattern4::CellGradeLut::get(whiteForbidOverline_)} {}

int IncrementalPatternEvaluator::evaluate(const Board& board, Stone perspective) const {
    return PatternEvaluator(config_).evaluate(board, perspective);
}

void IncrementalPatternEvaluator::updateLine(const Board& board, int lineId) noexcept {
    const std::size_t idx = static_cast<std::size_t>(lineId);
    const LineDesc& desc = kLines[idx];

    const PackedCounts& oldB = lineBlack_[idx];
    totalBlack_.five -= static_cast<int>(oldB.five);
    totalBlack_.openFour -= static_cast<int>(oldB.openFour);
    totalBlack_.closedFour -= static_cast<int>(oldB.closedFour);
    totalBlack_.openThree -= static_cast<int>(oldB.openThree);
    totalBlack_.closedThree -= static_cast<int>(oldB.closedThree);
    totalBlack_.openTwo -= static_cast<int>(oldB.openTwo);
    totalBlack_.closedTwo -= static_cast<int>(oldB.closedTwo);

    const PackedCounts& oldW = lineWhite_[idx];
    totalWhite_.five -= static_cast<int>(oldW.five);
    totalWhite_.openFour -= static_cast<int>(oldW.openFour);
    totalWhite_.closedFour -= static_cast<int>(oldW.closedFour);
    totalWhite_.openThree -= static_cast<int>(oldW.openThree);
    totalWhite_.closedThree -= static_cast<int>(oldW.closedThree);
    totalWhite_.openTwo -= static_cast<int>(oldW.openTwo);
    totalWhite_.closedTwo -= static_cast<int>(oldW.closedTwo);

    std::uint64_t raw = 0ULL;
    if (lineId < 15) {
        raw = board.rowBits(lineId);
    } else if (lineId < 30) {
        raw = board.colBits(lineId - 15);
    } else if (lineId < 51) {
        // lineId 30..50 corresponds to diff = c - r in [-10..+10] -> diag1 id = diff + 14 in [4..24]
        raw = board.diag1Bits((lineId - 30) + 4);
    } else {
        // lineId 51..71 corresponds to sum = r + c in [4..24] -> diag2 id = sum in [4..24]
        raw = board.diag2Bits((lineId - 51) + 4);
    }
    // The padded raw bit string (walls = 0b11, which also encodes the line length) is a
    // complete key: pattern counts depend only on cell contents + length, never on line id.
    const std::uint64_t key = raw;
    PatternCacheSlot& slot = patternCache_[static_cast<std::size_t>(
        (key * 0x9E3779B97F4A7C15ULL) >> (64 - kPatternCacheBits))];
    if (slot.key != key) {
        std::uint64_t bits = raw >> (Board::kBitlinePad * 2);

        std::array<Stone, Board::kSize> buf{};
        int blackStones = 0;
        int whiteStones = 0;
        for (int i = 0; i < desc.len; ++i) {
            const std::uint64_t code = bits & 0x3ULL;
            bits >>= 2U;
            const Stone s = static_cast<Stone>(code);
            buf[static_cast<std::size_t>(i)] = s;
            blackStones += (code == 1ULL) ? 1 : 0;
            whiteStones += (code == 2ULL) ? 1 : 0;
        }

        PatternCounts newBlack{};
        if (blackStones >= 2) {
            PatternEvaluator::scanLine(buf.data(), desc.len, Stone::Black, blackForbidOverline_,
                                       newBlack);
        }

        PatternCounts newWhite{};
        if (whiteStones >= 2) {
            PatternEvaluator::scanLine(buf.data(), desc.len, Stone::White, whiteForbidOverline_,
                                       newWhite);
        }

        slot.key = key;
        slot.black = packCounts(newBlack);
        slot.white = packCounts(newWhite);
    }

    lineBlack_[idx] = slot.black;
    lineWhite_[idx] = slot.white;
    addPacked(totalBlack_, slot.black);
    addPacked(totalWhite_, slot.white);
}

TacticalSummary IncrementalPatternEvaluator::tacticalSummary(Stone perspective) const {
    TacticalSummary ts{};
    if (perspective == Stone::Empty) {
        return ts;
    }
    const PatternCounts own = effectiveCounts(perspective);
    const PatternCounts opp = effectiveCounts(opposite(perspective));
    ts.ownFive = own.five;
    ts.oppFive = opp.five;
    ts.ownFour = own.openFour + own.closedFour;
    ts.oppFour = opp.openFour + opp.closedFour;
    ts.ownOpenThree = own.openThree;
    ts.oppOpenThree = opp.openThree;
    ts.ownClosedThree = own.closedThree;
    ts.oppClosedThree = opp.closedThree;
    return ts;
}

void IncrementalPatternEvaluator::updateCellDir(int cell, int dir, std::uint64_t w, bool log,
                                                int mover) noexcept {
    const bool centerEmpty = ((w >> 10U) & 0x3ULL) == 0ULL;
    for (std::size_t ci = 0; ci < 2U; ++ci) {
        pattern4::DirPack& pack = cellPack_[ci][static_cast<std::size_t>(cell)];
        const std::uint8_t oldCode = pattern4::dirCode(pack, dir);
        // A freshly placed stone only BLOCKS the other colour: its threats can vanish but never
        // appear, so a zero code stays zero.
        if (mover >= 0 && static_cast<int>(ci) != mover && oldCode == 0) {
            continue;
        }
        std::uint8_t code = 0;
        if (centerEmpty && lineLut_[ci]->mayThreaten(w)) {
            code = pattern4::kThreatCode[static_cast<std::size_t>(lineLut_[ci]->classifyKnown(w))];
        }
        if (oldCode == code) {
            continue;
        }
        if (log) {
            cellLog_[static_cast<std::size_t>(cellLogTop_++)] =
                CellUndoEntry{static_cast<std::uint8_t>(cell), static_cast<std::uint8_t>(ci), pack};
        }
        const pattern4::Grade oldGrade = pattern4::CellGradeLut::gradeOf(gradeLut_[ci]->entry(pack));
        pack = pattern4::setDirCode(pack, dir, code);
        const pattern4::Grade newGrade = pattern4::CellGradeLut::gradeOf(gradeLut_[ci]->entry(pack));
        if (oldGrade != newGrade) {
            pattern4::CellCounts& counts = cellCounts_[ci];
            if (oldGrade != pattern4::Grade::None) {
                --counts.n[static_cast<std::size_t>(oldGrade)];
            }
            if (newGrade != pattern4::Grade::None) {
                ++counts.n[static_cast<std::size_t>(newGrade)];
            }
        }
    }
}

void IncrementalPatternEvaluator::updateCellsAround(const Board& board, Move m, bool log,
                                                    int mover) noexcept {
    if constexpr (!pattern4::kEnableCellTable) {
        return;
    }
    if (!m.isValid()) {
        return;
    }
    for (int dir = 0; dir < 4; ++dir) {
        std::uint64_t raw = 0ULL;
        int p = 0;
        int len = Board::kSize;
        int r0 = 0;
        int c0 = 0;
        int dr = 0;
        int dc = 0;
        switch (dir) {
            case 0:
                raw = board.rowBits(m.r);
                p = m.c;
                r0 = m.r;
                dc = 1;
                break;
            case 1:
                raw = board.colBits(m.c);
                p = m.r;
                c0 = m.c;
                dr = 1;
                break;
            case 2: {
                raw = board.diag1Bits(m.c - m.r + (Board::kSize - 1));
                p = (m.r < m.c) ? m.r : m.c;
                len = Board::kSize - (m.c >= m.r ? m.c - m.r : m.r - m.c);
                r0 = m.r - p;
                c0 = m.c - p;
                dr = 1;
                dc = 1;
                break;
            }
            default: {
                const int sum = m.r + m.c;
                raw = board.diag2Bits(sum);
                p = (m.r < (Board::kSize - 1) - m.c) ? m.r : (Board::kSize - 1) - m.c;
                len = (sum < Board::kSize) ? sum + 1 : 2 * Board::kSize - 1 - sum;
                r0 = m.r - p;
                c0 = m.c + p;
                dr = 1;
                dc = -1;
                break;
            }
        }
        if (len < 5) {
            continue;
        }
        const int qLo = (p > 5) ? p - 5 : 0;
        const int qHi = (p + 5 < len - 1) ? p + 5 : len - 1;
        for (int q = qLo; q <= qHi; ++q) {
            const std::uint64_t w = raw >> static_cast<unsigned>(2 * q);
            // Occupied cells (other than the stone just placed) already hold zero codes.
            if (mover >= 0 && q != p && ((w >> 10U) & 0x3ULL) != 0ULL) {
                continue;
            }
            updateCellDir((r0 + q * dr) * Board::kSize + (c0 + q * dc), dir, w, log, mover);
        }
    }
}

PatternCounts IncrementalPatternEvaluator::effectiveCounts(Stone colour) const noexcept {
    const bool black = (colour == Stone::Black);
    PatternCounts counts = black ? totalBlack_ : totalWhite_;
    if constexpr (pattern4::kEnableCellTable) {
        PatternEvaluator::applyCellThreats(counts, cellCounts_[black ? 0U : 1U],
                                           black ? blackForbidOverline_ : whiteForbidOverline_);
    }
    return counts;
}

pattern4::Grade IncrementalPatternEvaluator::cellGrade(Stone colour, Move m) const noexcept {
    if (!m.isValid() || (colour != Stone::Black && colour != Stone::White)) {
        return pattern4::Grade::None;
    }
    const std::size_t ci = (colour == Stone::Black) ? 0U : 1U;
    return pattern4::CellGradeLut::gradeOf(gradeLut_[ci]->entry(
        cellPack_[ci][static_cast<std::size_t>(m.r * Board::kSize + m.c)]));
}

void IncrementalPatternEvaluator::updateLinesThrough(const Board& board, Move m) noexcept {
    if (!m.isValid()) {
        return;
    }

    // Horizontal row
    updateLine(board, m.r);

    // Vertical column
    updateLine(board, 15 + m.c);

    // Main diagonal (\) if length >= 5
    const int diff = m.c - m.r;
    if (diff >= -10 && diff <= 10) {
        updateLine(board, 30 + (diff + 10));
    }

    // Anti-diagonal (/) if length >= 5
    const int sum = m.r + m.c;
    if (sum >= 4 && sum <= 24) {
        updateLine(board, 51 + (sum - 4));
    }
}

void IncrementalPatternEvaluator::reset(const Board& board) {
    undoTop_ = 0;
    lineBlack_.fill(PackedCounts{});
    lineWhite_.fill(PackedCounts{});
    totalBlack_ = PatternCounts{};
    totalWhite_ = PatternCounts{};
    blackCenter_ = 0;
    whiteCenter_ = 0;

    for (int id = 0; id < kLineCount; ++id) {
        updateLine(board, id);
    }

    for (const MoveRecord& rec : board.history()) {
        const int bonus = PatternEvaluator::centerBonus(rec.move.r, rec.move.c);
        if (rec.stone == Stone::Black) {
            blackCenter_ += bonus;
        } else if (rec.stone == Stone::White) {
            whiteCenter_ += bonus;
        }
    }

    if constexpr (pattern4::kEnableCellTable) {
        cellPack_[0].fill(0);
        cellPack_[1].fill(0);
        cellCounts_ = {};
        cellLogTop_ = 0;
        for (int r = 0; r < Board::kSize; ++r) {
            for (int c = 0; c < Board::kSize; ++c) {
                if (!board.isEmpty(r, c)) {
                    continue;
                }
                for (int dir = 0; dir < 4; ++dir) {
                    updateCellDir(r * Board::kSize + c, dir, board.window11(r, c, dir), false, -1);
                }
            }
        }
    }
}

void IncrementalPatternEvaluator::onMakeMove(const Board& board, Move m, Stone s) {
    const int bonus = PatternEvaluator::centerBonus(m.r, m.c);
    if (s == Stone::Black) {
        blackCenter_ += bonus;
    } else if (s == Stone::White) {
        whiteCenter_ += bonus;
    }

    if (undoTop_ < kMaxUndoDepth) {
        EvalUndo& u = undoStack_[static_cast<std::size_t>(undoTop_++)];
        u.prevTotalBlack = totalBlack_;
        u.prevTotalWhite = totalWhite_;
        u.lineCount = 0;

        if (m.isValid()) {
            auto saveAndUpdate = [&](int lineId) noexcept {
                const std::size_t idx = static_cast<std::size_t>(lineId);
                const std::size_t slot = static_cast<std::size_t>(u.lineCount++);
                u.lineIds[slot] = static_cast<std::uint8_t>(lineId);
                u.oldBlack[slot] = lineBlack_[idx];
                u.oldWhite[slot] = lineWhite_[idx];
                updateLine(board, lineId);
            };

            saveAndUpdate(m.r);
            saveAndUpdate(15 + m.c);

            const int diff = m.c - m.r;
            if (diff >= -10 && diff <= 10) {
                saveAndUpdate(30 + (diff + 10));
            }

            const int sum = m.r + m.c;
            if (sum >= 4 && sum <= 24) {
                saveAndUpdate(51 + (sum - 4));
            }
        }
        if constexpr (pattern4::kEnableCellTable) {
            u.prevCells = cellCounts_;
            u.cellLogStart = static_cast<std::uint16_t>(cellLogTop_);
            u.cellLogged = (cellLogTop_ + kMaxCellChangesPerMove <= kCellLogCapacity);
            updateCellsAround(board, m, u.cellLogged, (s == Stone::Black) ? 0 : (s == Stone::White ? 1 : -1));
        }
        return;
    }

    updateLinesThrough(board, m);
    updateCellsAround(board, m, false, -1);
}

void IncrementalPatternEvaluator::onUnmakeMove(const Board& board, Move m, Stone s) {
    const int bonus = PatternEvaluator::centerBonus(m.r, m.c);
    if (s == Stone::Black) {
        blackCenter_ -= bonus;
    } else if (s == Stone::White) {
        whiteCenter_ -= bonus;
    }

    if (undoTop_ > 0) {
        const EvalUndo& u = undoStack_[static_cast<std::size_t>(--undoTop_)];
        for (std::uint8_t i = 0; i < u.lineCount; ++i) {
            const std::size_t idx = static_cast<std::size_t>(u.lineIds[static_cast<std::size_t>(i)]);
            lineBlack_[idx] = u.oldBlack[static_cast<std::size_t>(i)];
            lineWhite_[idx] = u.oldWhite[static_cast<std::size_t>(i)];
        }
        totalBlack_ = u.prevTotalBlack;
        totalWhite_ = u.prevTotalWhite;
        if constexpr (pattern4::kEnableCellTable) {
            if (u.cellLogged) {
                while (cellLogTop_ > u.cellLogStart) {
                    const CellUndoEntry& e = cellLog_[static_cast<std::size_t>(--cellLogTop_)];
                    cellPack_[e.colour][e.cell] = e.oldPack;
                }
                cellCounts_ = u.prevCells;
            } else {
                updateCellsAround(board, m, false, -1);
            }
        }
        return;
    }

    updateLinesThrough(board, m);
    updateCellsAround(board, m, false, -1);
}

int IncrementalPatternEvaluator::evaluateCurrent(Stone perspective) const {
    if (perspective == Stone::Empty) {
        return 0;
    }
    const PatternCounts black = effectiveCounts(Stone::Black);
    const PatternCounts white = effectiveCounts(Stone::White);
    if (perspective == Stone::Black) {
        return PatternEvaluator::scoreSideForColor(black, white, blackCenter_, whiteCenter_,
                                                   Stone::Black, config_.forbiddenStone);
    }
    return PatternEvaluator::scoreSideForColor(white, black, whiteCenter_, blackCenter_,
                                               Stone::White, config_.forbiddenStone);
}

}  // namespace omok
