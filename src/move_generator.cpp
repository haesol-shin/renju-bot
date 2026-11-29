#include "omok/move_generator.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace omok {

namespace {

// Exact directional potential computed directly from an 11-cell 2-bit window `w11`
// where cell offset k in [-5..+5] is at bits [(k+5)*2 .. (k+5)*2+1]:
// 00 = Empty, 01 = Black, 10 = White, 11 = Wall/OOB.
inline int evalWindow11Exact(std::uint64_t w11, std::uint64_t sc, bool forbidOverline) noexcept {
    auto cellAt = [w11](int offset) noexcept -> std::uint64_t {
        return (w11 >> ((offset + 5) * 2)) & 0x3ULL;
    };

    int posStones = 0;
    int off = 1;
    while (off <= 5 && cellAt(off) == sc) {
        ++posStones;
        ++off;
    }
    const bool posOpen = (off <= 5 && cellAt(off) == 0ULL);
    int posGapStones = 0;
    if (posOpen) {
        int goff = off + 1;
        while (goff <= 5 && cellAt(goff) == sc) {
            ++posGapStones;
            ++goff;
        }
    }

    int negStones = 0;
    off = -1;
    while (off >= -5 && cellAt(off) == sc) {
        ++negStones;
        --off;
    }
    const bool negOpen = (off >= -5 && cellAt(off) == 0ULL);
    int negGapStones = 0;
    if (negOpen) {
        int goff = off - 1;
        while (goff >= -5 && cellAt(goff) == sc) {
            ++negGapStones;
            --goff;
        }
    }

    const int len = 1 + posStones + negStones;
    const int openEnds = (posOpen ? 1 : 0) + (negOpen ? 1 : 0);
    int total = 0;

    if (len == 5 || (!forbidOverline && len >= 5)) {
        total += 100000;
    } else if (len == 4) {
        if (openEnds == 2) {
            total += 18000;
        } else if (openEnds == 1) {
            total += 4000;
        }
    } else if (len == 3) {
        if (openEnds == 2) {
            total += 2600;
        } else if (openEnds == 1) {
            total += 400;
        }
    } else if (len == 2) {
        if (openEnds == 2) {
            total += 280;
        } else if (openEnds == 1) {
            total += 55;
        }
    }

    if (posGapStones > 0) {
        const int bridged = len + posGapStones;
        if (bridged == 4 || (!forbidOverline && bridged >= 4)) {
            total += 3200;
        } else if (bridged == 3 && negOpen) {
            total += 1100;
        }
    }
    if (negGapStones > 0) {
        const int bridged = len + negGapStones;
        if (bridged == 4 || (!forbidOverline && bridged >= 4)) {
            total += 3200;
        } else if (bridged == 3 && posOpen) {
            total += 1100;
        }
    }

    return total;
}

// 8-neighbor 16-bit LUT (65,536 entries * 8 bytes = 512 KB, L2/L3 resident).
// All directional potential weights are exact multiples of 5, so dividing by 5 fits in uint16_t.
struct alignas(8) DirLutEntry {
    std::uint16_t blackForbid5;
    std::uint16_t blackAllow5;
    std::uint16_t whiteForbid5;
    std::uint16_t whiteAllow5;
};

struct DirPotentialLut {
    std::array<DirLutEntry, 65536> entries{};

    DirPotentialLut() {
        for (std::uint32_t key = 0; key < 65536U; ++key) {
            // Reconstruct w11 with walls (0b11) at offsets -5 and +5, empty (0b00) at 0.
            const std::uint64_t neg4 = static_cast<std::uint64_t>(key & 0xFFU);
            const std::uint64_t pos4 = static_cast<std::uint64_t>((key >> 8U) & 0xFFU);
            const std::uint64_t w11 = 0x3ULL | (neg4 << 2U) | (pos4 << 12U) | (0x3ULL << 20U);

            DirLutEntry e{};
            e.blackForbid5 = static_cast<std::uint16_t>(evalWindow11Exact(w11, 1ULL, true) / 5);
            e.blackAllow5 = static_cast<std::uint16_t>(evalWindow11Exact(w11, 1ULL, false) / 5);
            e.whiteForbid5 = static_cast<std::uint16_t>(evalWindow11Exact(w11, 2ULL, true) / 5);
            e.whiteAllow5 = static_cast<std::uint16_t>(evalWindow11Exact(w11, 2ULL, false) / 5);
            entries[key] = e;
        }
    }
};

const DirPotentialLut& dirLut() noexcept {
    static const DirPotentialLut kLut;
    return kLut;
}

inline int lookupDirPotential(const std::array<DirLutEntry, 65536>& entries, std::uint64_t w11,
                              std::uint16_t key, std::uint64_t sc, bool forbidOverline) noexcept {
    // Only if offset -4 or +4 is our stone AND offset -5 or +5 is empty/our stone can cell ±5
    // affect the result (overline or 5-cell gap). Handle that <0.5% case with exact w11 eval.
    const std::uint64_t neg4 = key & 0x3U;
    const std::uint64_t pos4 = (key >> 14U) & 0x3U;
    if ((neg4 == sc && (w11 & 0x3ULL) != 0x3ULL) ||
        (pos4 == sc && ((w11 >> 20U) & 0x3ULL) != 0x3ULL)) {
        return evalWindow11Exact(w11, sc, forbidOverline);
    }

    const DirLutEntry& e = entries[key];
    if (sc == 1ULL) {
        return static_cast<int>(forbidOverline ? e.blackForbid5 : e.blackAllow5) * 5;
    }
    return static_cast<int>(forbidOverline ? e.whiteForbid5 : e.whiteAllow5) * 5;
}

inline int scoreMoveFast(const Board& board, const std::array<DirLutEntry, 65536>& entries,
                         int r, int c, std::uint64_t ownSc, std::uint64_t oppSc,
                         bool ownForbidOverline, bool oppForbidOverline) noexcept {
    int attack = 0;
    int defend = 0;
    for (int dir = 0; dir < 4; ++dir) {
        const std::uint64_t w11 = board.window11(r, c, dir);
        const std::uint16_t key =
            static_cast<std::uint16_t>(((w11 >> 2U) & 0xFFULL) | ((w11 >> 4U) & 0xFF00ULL));
        const DirLutEntry& e = entries[key];
        const std::uint64_t neg4 = key & 0x3U;
        const std::uint64_t pos4 = (key >> 14U) & 0x3U;
        const bool extOpenNeg = (w11 & 0x3ULL) != 0x3ULL;
        const bool extOpenPos = ((w11 >> 20U) & 0x3ULL) != 0x3ULL;

        if ((neg4 == ownSc && extOpenNeg) || (pos4 == ownSc && extOpenPos)) {
            attack += evalWindow11Exact(w11, ownSc, ownForbidOverline);
        } else if (ownSc == 1ULL) {
            attack += static_cast<int>(ownForbidOverline ? e.blackForbid5 : e.blackAllow5) * 5;
        } else {
            attack += static_cast<int>(ownForbidOverline ? e.whiteForbid5 : e.whiteAllow5) * 5;
        }

        if ((neg4 == oppSc && extOpenNeg) || (pos4 == oppSc && extOpenPos)) {
            defend += evalWindow11Exact(w11, oppSc, oppForbidOverline);
        } else if (oppSc == 1ULL) {
            defend += static_cast<int>(oppForbidOverline ? e.blackForbid5 : e.blackAllow5) * 5;
        } else {
            defend += static_cast<int>(oppForbidOverline ? e.whiteForbid5 : e.whiteAllow5) * 5;
        }
    }
    const int dr = (r >= 7) ? (r - 7) : (7 - r);
    const int dc = (c >= 7) ? (c - 7) : (7 - c);
    return attack + (defend * 9) / 10 + (7 - (dr > dc ? dr : dc)) * 4;
}

}  // namespace

int CandidateMoveGenerator::evaluateDirectionalPotential(const Board& board, Move m, Stone stone,
                                                         bool forbidOverline) noexcept {
    const auto& entries = dirLut().entries;
    const std::uint64_t sc = static_cast<std::uint64_t>(stone);
    int total = 0;
    for (int dir = 0; dir < 4; ++dir) {
        const std::uint64_t w11 = board.window11(m.r, m.c, dir);
        const std::uint16_t key =
            static_cast<std::uint16_t>(((w11 >> 2U) & 0xFFULL) | ((w11 >> 4U) & 0xFF00ULL));
        total += lookupDirPotential(entries, w11, key, sc, forbidOverline);
    }
    return total;
}

int CandidateMoveGenerator::heuristicMoveScore(const Board& board, Move m,
                                               Stone sideToMove) const noexcept {
    const Stone opp = opposite(sideToMove);
    return scoreMoveFast(board, dirLut().entries, m.r, m.c, static_cast<std::uint64_t>(sideToMove),
                         static_cast<std::uint64_t>(opp),
                         sideToMove == renjuChecker_.ruleConfig().forbiddenStone,
                         opp == renjuChecker_.ruleConfig().forbiddenStone);
}

TacticalStatus CandidateMoveGenerator::generateForSearch(
    const Board& board, Stone sideToMove, std::array<ScoredMove, kBoardCells>& outMoves,
    int& outCount, bool lazyForbiddenCheck) const noexcept {
    outCount = 0;
    if (board.isFull() || sideToMove == Stone::Empty) {
        return TacticalStatus::Normal;
    }

    // Stage 1: Empty board -> center (7, 7).
    if (board.moveCount() == 0) {
        outMoves[0] = ScoredMove{Move{7, 7}, 0};
        outCount = 1;
        return TacticalStatus::Normal;
    }

    const Stone opp = opposite(sideToMove);

    std::array<Move, 8> oppWins{};
    int oppWinCount = 0;

    // Stage 2 & 3 combined: check immediate win for sideToMove and collect opponent 4 threats
    // using incremental row bitmasks + C++20 std::countr_zero.
    for (int r = 0; r < Board::kSize; ++r) {
        const std::uint16_t emptyMask = board.emptyRowMask(r);
        if (emptyMask == 0U) {
            continue;
        }
        const std::uint16_t ownAdj = static_cast<std::uint16_t>(emptyMask & board.adjRowMask(sideToMove, r));
        const std::uint16_t oppAdj = static_cast<std::uint16_t>(emptyMask & board.adjRowMask(opp, r));
        std::uint16_t bits = static_cast<std::uint16_t>(ownAdj | oppAdj);
        while (bits != 0U) {
            const int c = std::countr_zero(bits);
            const std::uint16_t bit = static_cast<std::uint16_t>(1U << c);
            bits = static_cast<std::uint16_t>(bits & (bits - 1U));
            const Move m{r, c};
            if ((ownAdj & bit) != 0U && winChecker_.wouldWin(board, m, sideToMove)) {
                outMoves[0] = ScoredMove{m, 1000000};
                outCount = 1;
                return TacticalStatus::ImmediateWin;
            }
            if ((oppAdj & bit) != 0U && winChecker_.wouldWin(board, m, opp)) {
                if (oppWinCount < static_cast<int>(oppWins.size())) {
                    oppWins[static_cast<std::size_t>(oppWinCount++)] = m;
                } else {
                    ++oppWinCount;
                }
            }
        }
    }

    if (oppWinCount >= 2) {
        return TacticalStatus::OpponentUnstoppable;
    }
    if (oppWinCount == 1) {
        const Move def = oppWins[0];
        if (renjuChecker_.isForbidden(board, def, sideToMove)) {
            return TacticalStatus::OpponentUnstoppable;
        }
        outMoves[0] = ScoredMove{def, 500000};
        outCount = 1;
        return TacticalStatus::ForcedDefense;
    }

    // Stage 4: Radius-2 empty cells via incremental dist2RowMask + 4-dir LUT scoring.
    const bool needForbiddenCheck =
        (!lazyForbiddenCheck) && (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
    const auto& entries = dirLut().entries;
    const std::uint64_t ownSc = static_cast<std::uint64_t>(sideToMove);
    const std::uint64_t oppSc = static_cast<std::uint64_t>(opp);
    const bool ownForbidOverline = (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
    const bool oppForbidOverline = (opp == renjuChecker_.ruleConfig().forbiddenStone);

    for (int r = 0; r < Board::kSize; ++r) {
        std::uint16_t bits = static_cast<std::uint16_t>(board.emptyRowMask(r) & board.dist2RowMask(r));
        while (bits != 0U) {
            const int c = std::countr_zero(bits);
            bits = static_cast<std::uint16_t>(bits & (bits - 1U));
            const Move m{r, c};
            if (needForbiddenCheck && renjuChecker_.isForbidden(board, m, sideToMove)) {
                continue;
            }
            outMoves[static_cast<std::size_t>(outCount++)] =
                ScoredMove{m, scoreMoveFast(board, entries, r, c, ownSc, oppSc,
                                            ownForbidOverline, oppForbidOverline)};
        }
    }

    // Stage 5: Full-board legal fallback if radius-2 yielded nothing.
    if (outCount == 0) {
        for (int r = 0; r < Board::kSize; ++r) {
            std::uint16_t bits = board.emptyRowMask(r);
            while (bits != 0U) {
                const int c = std::countr_zero(bits);
                bits = static_cast<std::uint16_t>(bits & (bits - 1U));
                const Move m{r, c};
                if (!renjuChecker_.isForbidden(board, m, sideToMove)) {
                    outMoves[static_cast<std::size_t>(outCount++)] =
                        ScoredMove{m, heuristicMoveScore(board, m, sideToMove)};
                }
            }
        }
    }

    // Stage 6: Extreme fallback (all empty cells are forbidden).
    if (outCount == 0) {
        for (int r = 0; r < Board::kSize; ++r) {
            const std::uint16_t bits = board.emptyRowMask(r);
            if (bits != 0U) {
                outMoves[0] = ScoredMove{Move{r, std::countr_zero(bits)}, 0};
                outCount = 1;
                return TacticalStatus::Normal;
            }
        }
    }

    return TacticalStatus::Normal;
}

std::vector<Move> CandidateMoveGenerator::generate(const Board& board, Stone sideToMove) const {
    if (board.isFull() || sideToMove == Stone::Empty) {
        return {};
    }

    // Stage 1: Empty board -> center (7, 7).
    if (board.moveCount() == 0) {
        return {Move{7, 7}};
    }

    const Stone opp = opposite(sideToMove);
    std::vector<Move> legalDefenses;

    // Stage 2 & 3: Immediate win for sideToMove, plus opponent immediate winning cells.
    for (int r = 0; r < Board::kSize; ++r) {
        const std::uint16_t emptyMask = board.emptyRowMask(r);
        if (emptyMask == 0U) {
            continue;
        }
        const std::uint16_t ownAdj = static_cast<std::uint16_t>(emptyMask & board.adjRowMask(sideToMove, r));
        const std::uint16_t oppAdj = static_cast<std::uint16_t>(emptyMask & board.adjRowMask(opp, r));
        std::uint16_t bits = static_cast<std::uint16_t>(ownAdj | oppAdj);
        while (bits != 0U) {
            const int c = std::countr_zero(bits);
            const std::uint16_t bit = static_cast<std::uint16_t>(1U << c);
            bits = static_cast<std::uint16_t>(bits & (bits - 1U));
            const Move m{r, c};
            if ((ownAdj & bit) != 0U && winChecker_.wouldWin(board, m, sideToMove)) {
                return {m};
            }
            if ((oppAdj & bit) != 0U && winChecker_.wouldWin(board, m, opp)) {
                if (!renjuChecker_.isForbidden(board, m, sideToMove)) {
                    legalDefenses.push_back(m);
                }
            }
        }
    }

    if (!legalDefenses.empty()) {
        std::stable_sort(legalDefenses.begin(), legalDefenses.end(),
                         [&](Move a, Move b) {
                             return heuristicMoveScore(board, a, sideToMove) >
                                    heuristicMoveScore(board, b, sideToMove);
                         });
        return legalDefenses;
    }

    // Stage 4: Radius-2 empty cells around existing stones, filtered by legality.
    std::vector<ScoredMove> scored;
    scored.reserve(64);
    for (int r = 0; r < Board::kSize; ++r) {
        std::uint16_t bits = static_cast<std::uint16_t>(board.emptyRowMask(r) & board.dist2RowMask(r));
        while (bits != 0U) {
            const int c = std::countr_zero(bits);
            bits = static_cast<std::uint16_t>(bits & (bits - 1U));
            const Move m{r, c};
            if (!renjuChecker_.isForbidden(board, m, sideToMove)) {
                scored.push_back(ScoredMove{m, heuristicMoveScore(board, m, sideToMove)});
            }
        }
    }

    // Stage 5: Full-board legal fallback if radius-2 yielded no legal moves.
    if (scored.empty()) {
        for (int r = 0; r < Board::kSize; ++r) {
            std::uint16_t bits = board.emptyRowMask(r);
            while (bits != 0U) {
                const int c = std::countr_zero(bits);
                bits = static_cast<std::uint16_t>(bits & (bits - 1U));
                const Move m{r, c};
                if (!renjuChecker_.isForbidden(board, m, sideToMove)) {
                    scored.push_back(ScoredMove{m, heuristicMoveScore(board, m, sideToMove)});
                }
            }
        }
    }

    if (!scored.empty()) {
        std::stable_sort(scored.begin(), scored.end(),
                         [](const ScoredMove& a, const ScoredMove& b) {
                             return a.score > b.score;
                         });
        std::vector<Move> result;
        result.reserve(scored.size());
        for (const ScoredMove& sm : scored) {
            result.push_back(sm.move);
        }
        return result;
    }

    // Stage 6: Extreme fallback (all empty cells are forbidden) -> first empty cell.
    for (int r = 0; r < Board::kSize; ++r) {
        for (int c = 0; c < Board::kSize; ++c) {
            if (board.isEmpty(r, c)) {
                return {Move{r, c}};
            }
        }
    }

    return {};
}

}  // namespace omok
