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

// Compact 8-neighbor 16-bit LUT (65,536 entries * 2 bytes = 128 KB, L2 resident).
// Unique directional potential values are interned into a 64-entry score table (256 bytes, L1D).
struct DirLutEntry {
    std::uint8_t blackForbidIdx;
    std::uint8_t whiteAllowIdx;
};
static_assert(sizeof(DirLutEntry) == 2, "DirLutEntry must be 2 bytes");

struct DirPotentialLut {
    alignas(64) std::array<int, 64> scoreTable_{};
    std::array<DirLutEntry, 65536> entries{};
    int uniqueCount = 0;

    std::uint8_t internScore(int val) noexcept {
        for (int i = 0; i < uniqueCount; ++i) {
            if (scoreTable_[static_cast<std::size_t>(i)] == val) {
                return static_cast<std::uint8_t>(i);
            }
        }
        if (uniqueCount < static_cast<int>(scoreTable_.size())) {
            const int idx = uniqueCount++;
            scoreTable_[static_cast<std::size_t>(idx)] = val;
            return static_cast<std::uint8_t>(idx);
        }
        return 0U;
    }

    DirPotentialLut() {
        for (std::uint32_t key = 0; key < 65536U; ++key) {
            // Reconstruct w11 with walls (0b11) at offsets -5 and +5, empty (0b00) at 0.
            const std::uint64_t neg4 = static_cast<std::uint64_t>(key & 0xFFU);
            const std::uint64_t pos4 = static_cast<std::uint64_t>((key >> 8U) & 0xFFU);
            const std::uint64_t w11 = 0x3ULL | (neg4 << 2U) | (pos4 << 12U) | (0x3ULL << 20U);

            DirLutEntry e{};
            e.blackForbidIdx = internScore(evalWindow11Exact(w11, 1ULL, true));
            e.whiteAllowIdx = internScore(evalWindow11Exact(w11, 2ULL, false));
            entries[key] = e;
        }
    }
};

const DirPotentialLut& dirLut() noexcept {
    static const DirPotentialLut kLut;
    return kLut;
}

inline int lookupDirPotential(const DirPotentialLut& lut, std::uint64_t w11, std::uint16_t key,
                              std::uint64_t sc, bool forbidOverline) noexcept {
    const bool isStandardBlack = (sc == 1ULL && forbidOverline);
    const bool isStandardWhite = (sc == 2ULL && !forbidOverline);
    if (!isStandardBlack && !isStandardWhite) {
        return evalWindow11Exact(w11, sc, forbidOverline);
    }

    // Only if offset -4 or +4 is our stone (with ±5 not wall), or offset -4/+4 is empty
    // with ±5 == our stone (bridged 5-cell pattern), can cell ±5 affect the result.
    const std::uint64_t neg4 = key & 0x3U;
    const std::uint64_t pos4 = (key >> 14U) & 0x3U;
    const std::uint64_t neg5 = w11 & 0x3ULL;
    const std::uint64_t pos5 = (w11 >> 20U) & 0x3ULL;
    if ((neg4 == sc && neg5 != 0x3ULL) || (pos4 == sc && pos5 != 0x3ULL) ||
        (neg4 == 0ULL && neg5 == sc) || (pos4 == 0ULL && pos5 == sc)) {
        return evalWindow11Exact(w11, sc, forbidOverline);
    }

    const DirLutEntry& e = lut.entries[key];
    return lut.scoreTable_[isStandardBlack ? e.blackForbidIdx : e.whiteAllowIdx];
}

template <bool OwnIsBlack>
inline int scoreMoveFast(const Board& board, const DirPotentialLut& lut, int r, int c) noexcept {
    constexpr std::uint64_t kOwnSc = OwnIsBlack ? 1ULL : 2ULL;
    constexpr std::uint64_t kOppSc = OwnIsBlack ? 2ULL : 1ULL;
    constexpr bool kOwnForbid = OwnIsBlack;
    constexpr bool kOppForbid = !OwnIsBlack;

    int attack = 0;
    int defend = 0;
    for (int dir = 0; dir < 4; ++dir) {
        const std::uint64_t w11 = board.window11(r, c, dir);
        const std::uint16_t key =
            static_cast<std::uint16_t>(((w11 >> 2U) & 0xFFULL) | ((w11 >> 4U) & 0xFF00ULL));
        const DirLutEntry& e = lut.entries[key];
        const std::uint64_t neg4 = key & 0x3U;
        const std::uint64_t pos4 = (key >> 14U) & 0x3U;
        const std::uint64_t neg5 = w11 & 0x3ULL;
        const std::uint64_t pos5 = (w11 >> 20U) & 0x3ULL;

        if ((neg4 == kOwnSc && neg5 != 0x3ULL) || (pos4 == kOwnSc && pos5 != 0x3ULL) ||
            (neg4 == 0ULL && neg5 == kOwnSc) || (pos4 == 0ULL && pos5 == kOwnSc)) {
            attack += evalWindow11Exact(w11, kOwnSc, kOwnForbid);
        } else if constexpr (OwnIsBlack) {
            attack += lut.scoreTable_[e.blackForbidIdx];
        } else {
            attack += lut.scoreTable_[e.whiteAllowIdx];
        }

        if ((neg4 == kOppSc && neg5 != 0x3ULL) || (pos4 == kOppSc && pos5 != 0x3ULL) ||
            (neg4 == 0ULL && neg5 == kOppSc) || (pos4 == 0ULL && pos5 == kOppSc)) {
            defend += evalWindow11Exact(w11, kOppSc, kOppForbid);
        } else if constexpr (OwnIsBlack) {
            defend += lut.scoreTable_[e.whiteAllowIdx];
        } else {
            defend += lut.scoreTable_[e.blackForbidIdx];
        }
    }
    const int dr = (r >= 7) ? (r - 7) : (7 - r);
    const int dc = (c >= 7) ? (c - 7) : (7 - c);
    return attack + (defend * 9) / 10 + (7 - (dr > dc ? dr : dc)) * 4;
}

inline int scoreMoveExact(const Board& board, int r, int c, std::uint64_t ownSc,
                          std::uint64_t oppSc, bool ownForbidOverline,
                          bool oppForbidOverline) noexcept {
    int attack = 0;
    int defend = 0;
    for (int dir = 0; dir < 4; ++dir) {
        const std::uint64_t w11 = board.window11(r, c, dir);
        attack += evalWindow11Exact(w11, ownSc, ownForbidOverline);
        defend += evalWindow11Exact(w11, oppSc, oppForbidOverline);
    }
    const int dr = (r >= 7) ? (r - 7) : (7 - r);
    const int dc = (c >= 7) ? (c - 7) : (7 - c);
    return attack + (defend * 9) / 10 + (7 - (dr > dc ? dr : dc)) * 4;
}

}  // namespace

int CandidateMoveGenerator::evaluateDirectionalPotential(const Board& board, Move m, Stone stone,
                                                         bool forbidOverline) noexcept {
    const DirPotentialLut& lut = dirLut();
    const std::uint64_t sc = static_cast<std::uint64_t>(stone);
    int total = 0;
    for (int dir = 0; dir < 4; ++dir) {
        const std::uint64_t w11 = board.window11(m.r, m.c, dir);
        const std::uint16_t key =
            static_cast<std::uint16_t>(((w11 >> 2U) & 0xFFULL) | ((w11 >> 4U) & 0xFF00ULL));
        total += lookupDirPotential(lut, w11, key, sc, forbidOverline);
    }
    return total;
}

CandidateMoveGenerator::Pattern4Context CandidateMoveGenerator::makeContext(
    Stone sideToMove) const noexcept {
    const Stone forbidden = renjuChecker_.ruleConfig().forbiddenStone;
    const Stone opp = opposite(sideToMove);
    Pattern4Context ctx;
    ctx.side = sideToMove;
    ctx.ownForbidden = (sideToMove == forbidden);
    ctx.oppForbidden = (opp == forbidden);
    ctx.own = &pattern4::LineLut::get(sideToMove, ctx.ownForbidden);
    ctx.opp = &pattern4::LineLut::get(opp, ctx.oppForbidden);
    ctx.ownGrade = &pattern4::CellGradeLut::get(ctx.ownForbidden);
    ctx.oppGrade = &pattern4::CellGradeLut::get(ctx.oppForbidden);
    return ctx;
}

int CandidateMoveGenerator::scoreCell(const Board& board, int r, int c,
                                      const Pattern4Context& ctx, bool legalityKnown,
                                      bool& illegal) const noexcept {
    using pattern4::CellGradeLut;
    using pattern4::Grade;
    using pattern4::LineClass;

    // Combo bonuses sit on top of the summed directional potentials (historical scale:
    // five 100000, open four 18000, four 4000, open three 2600, closed three 400).
    constexpr int kAttackFourThree = 3000;
    constexpr int kAttackThreeThree = 2400;
    constexpr int kAttackFourFour = 9000;    // 2 * 4000 + 9000 >= 16200 (open-four tier)
    constexpr int kDefendFourThree = 2500;
    constexpr int kDefendThreeThree = 2000;
    constexpr int kDefendFourFour = 9500;    // 0.9 * 2 * 4000 + 9500 >= 16200
    constexpr int kFalseThreeDiscount = 2600 - 400;  // second "open three" is not real

    int attack = 0;
    int defend = 0;
    pattern4::DirPack ownPack = 0;
    pattern4::DirPack oppPack = 0;
    for (int dir = 0; dir < 4; ++dir) {
        const std::uint64_t w = board.window11(r, c, dir);
        const LineClass oc = ctx.own->classify(w);
        attack += pattern4::kLinePotential[static_cast<std::size_t>(oc)];
        ownPack = pattern4::setDirCode(ownPack, dir, pattern4::kThreatCode[static_cast<std::size_t>(oc)]);
        const LineClass pc = ctx.opp->classify(w);
        defend += pattern4::kLinePotential[static_cast<std::size_t>(pc)];
        oppPack = pattern4::setDirCode(oppPack, dir, pattern4::kThreatCode[static_cast<std::size_t>(pc)]);
    }

    const std::uint8_t ownEntry = ctx.ownGrade->entry(ownPack);
    const std::uint8_t oppEntry = ctx.oppGrade->entry(oppPack);
    const Grade ownG = CellGradeLut::gradeOf(ownEntry);
    const Grade oppG = CellGradeLut::gradeOf(oppEntry);

    illegal = false;
    bool falseThree = false;
    if (ctx.ownForbidden) {
        if (ownG == Grade::Forbidden) {
            illegal = true;
        } else if (CellGradeLut::maybeDoubleThree(ownEntry)) {
            // Black 3-3 needs the recursive false-three analysis: only these rare cells hit the checker.
            if (!legalityKnown && renjuChecker_.isForbidden(board, Move{r, c}, ctx.side)) {
                illegal = true;
            } else {
                falseThree = true;
            }
        }
    }

    if (falseThree) {
        attack -= kFalseThreeDiscount;
    }
    if (!illegal && pattern4::kEnableAttackComboBonus) {
        if (ownG == Grade::FourThree) {
            attack += kAttackFourThree;
        } else if (ownG == Grade::ThreeThree && !ctx.ownForbidden) {
            attack += kAttackThreeThree;
        }
    }
    if (!illegal && pattern4::kEnableDoubleFourBoost && ownG == Grade::FourFour &&
        !ctx.ownForbidden) {
        attack += kAttackFourFour;
    }

    int defendTotal = (defend * 9) / 10;
    if (pattern4::kEnableDefenseComboBonus) {
        if (ctx.oppForbidden && oppG == Grade::Forbidden) {
            defendTotal = 0;  // the forbidden colour cannot play there: nothing to defend
        } else if (oppG == Grade::FourThree) {
            defendTotal += kDefendFourThree;
        } else if (oppG == Grade::ThreeThree && !ctx.oppForbidden) {
            defendTotal += kDefendThreeThree;
        } else if (oppG == Grade::FourFour && !ctx.oppForbidden && pattern4::kEnableDoubleFourBoost) {
            defendTotal += kDefendFourFour;
        }
    }

    const int dr = (r >= 7) ? (r - 7) : (7 - r);
    const int dc = (c >= 7) ? (c - 7) : (7 - c);
    const int total = attack + defendTotal + (7 - (dr > dc ? dr : dc)) * 4;
    return illegal ? 0 : total;
}

int CandidateMoveGenerator::heuristicMoveScore(const Board& board, Move m,
                                               Stone sideToMove) const noexcept {
    if constexpr (pattern4::kEnableCellGenerator) {
        if (sideToMove == Stone::Black || sideToMove == Stone::White) {
            bool illegal = false;
            return scoreCell(board, m.r, m.c, makeContext(sideToMove), false, illegal);
        }
    }
    if (renjuChecker_.ruleConfig().forbiddenStone == Stone::Black) {
        const DirPotentialLut& lut = dirLut();
        if (sideToMove == Stone::Black) {
            return scoreMoveFast<true>(board, lut, m.r, m.c);
        }
        if (sideToMove == Stone::White) {
            return scoreMoveFast<false>(board, lut, m.r, m.c);
        }
    }
    const Stone opp = opposite(sideToMove);
    return scoreMoveExact(board, m.r, m.c, static_cast<std::uint64_t>(sideToMove),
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

    auto collectDist2 = [&](auto&& scorer) noexcept {
        for (int r = 0; r < Board::kSize; ++r) {
            std::uint16_t bits =
                static_cast<std::uint16_t>(board.emptyRowMask(r) & board.dist2RowMask(r));
            while (bits != 0U) {
                const int c = std::countr_zero(bits);
                bits = static_cast<std::uint16_t>(bits & (bits - 1U));
                const Move m{r, c};
                if (needForbiddenCheck && renjuChecker_.isForbidden(board, m, sideToMove)) {
                    continue;
                }
                outMoves[static_cast<std::size_t>(outCount++)] = ScoredMove{m, scorer(r, c)};
            }
        }
    };

    if constexpr (pattern4::kEnableCellGenerator) {
        const Pattern4Context ctx = makeContext(sideToMove);
        const bool dropForbidden =
            pattern4::kSkipForbiddenInLazyMode && lazyForbiddenCheck && ctx.ownForbidden;
        for (int r = 0; r < Board::kSize; ++r) {
            std::uint16_t bits =
                static_cast<std::uint16_t>(board.emptyRowMask(r) & board.dist2RowMask(r));
            while (bits != 0U) {
                const int c = std::countr_zero(bits);
                bits = static_cast<std::uint16_t>(bits & (bits - 1U));
                if (needForbiddenCheck && renjuChecker_.isForbidden(board, Move{r, c}, sideToMove)) {
                    continue;
                }
                bool illegal = false;
                const int score = scoreCell(board, r, c, ctx, needForbiddenCheck, illegal);
                if (illegal && dropForbidden) {
                    continue;
                }
                outMoves[static_cast<std::size_t>(outCount++)] = ScoredMove{Move{r, c}, score};
            }
        }
    } else if (renjuChecker_.ruleConfig().forbiddenStone == Stone::Black) {
        const DirPotentialLut& lut = dirLut();
        if (sideToMove == Stone::Black) {
            collectDist2(
                [&](int r, int c) noexcept { return scoreMoveFast<true>(board, lut, r, c); });
        } else {
            collectDist2(
                [&](int r, int c) noexcept { return scoreMoveFast<false>(board, lut, r, c); });
        }
    } else {
        const std::uint64_t ownSc = static_cast<std::uint64_t>(sideToMove);
        const std::uint64_t oppSc = static_cast<std::uint64_t>(opp);
        const bool ownForbidOverline = (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
        const bool oppForbidOverline = (opp == renjuChecker_.ruleConfig().forbiddenStone);
        collectDist2([&](int r, int c) noexcept {
            return scoreMoveExact(board, r, c, ownSc, oppSc, ownForbidOverline, oppForbidOverline);
        });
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
