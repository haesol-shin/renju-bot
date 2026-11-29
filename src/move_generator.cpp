#include "omok/move_generator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace omok {

namespace {

constexpr std::uint8_t kAdjBlack = 0x01U;
constexpr std::uint8_t kAdjWhite = 0x02U;
constexpr std::uint8_t kDistTwo = 0x04U;

void buildProximityMask(const Board& board, std::array<std::uint8_t, Board::kCellCount>& mask,
                        int& minR, int& maxR, int& minC, int& maxC) noexcept {
    mask.fill(0U);
    minR = Board::kSize;
    maxR = -1;
    minC = Board::kSize;
    maxC = -1;

    for (const MoveRecord& rec : board.history()) {
        const int r = rec.move.r;
        const int c = rec.move.c;
        const std::uint8_t adjBit = (rec.stone == Stone::Black) ? kAdjBlack : kAdjWhite;

        const int r2Min = std::max(0, r - 2);
        const int r2Max = std::min(Board::kSize - 1, r + 2);
        const int c2Min = std::max(0, c - 2);
        const int c2Max = std::min(Board::kSize - 1, c + 2);

        if (r2Min < minR) {
            minR = r2Min;
        }
        if (r2Max > maxR) {
            maxR = r2Max;
        }
        if (c2Min < minC) {
            minC = c2Min;
        }
        if (c2Max > maxC) {
            maxC = c2Max;
        }

        for (int nr = r2Min; nr <= r2Max; ++nr) {
            const int rowBase = nr * Board::kSize;
            for (int nc = c2Min; nc <= c2Max; ++nc) {
                mask[static_cast<std::size_t>(rowBase + nc)] |= kDistTwo;
            }
        }

        const int r1Min = std::max(0, r - 1);
        const int r1Max = std::min(Board::kSize - 1, r + 1);
        const int c1Min = std::max(0, c - 1);
        const int c1Max = std::min(Board::kSize - 1, c + 1);
        for (int nr = r1Min; nr <= r1Max; ++nr) {
            const int rowBase = nr * Board::kSize;
            for (int nc = c1Min; nc <= c1Max; ++nc) {
                mask[static_cast<std::size_t>(rowBase + nc)] |= adjBit;
            }
        }
    }
}

}  // namespace

int CandidateMoveGenerator::evaluateDirectionalPotential(const Board& board, Move m, Stone stone,
                                                         bool forbidOverline) noexcept {
    int total = 0;

    for (const auto& [dr, dc] : kDirections) {
        int posStones = 0;
        int r = m.r + dr;
        int c = m.c + dc;
        while (Board::isInBounds(r, c) && board.at(r, c) == stone) {
            ++posStones;
            r += dr;
            c += dc;
        }
        const bool posOpen = Board::isInBounds(r, c) && board.isEmpty(r, c);
        int posGapStones = 0;
        if (posOpen) {
            int gr = r + dr;
            int gc = c + dc;
            while (Board::isInBounds(gr, gc) && board.at(gr, gc) == stone) {
                ++posGapStones;
                gr += dr;
                gc += dc;
            }
        }

        int negStones = 0;
        r = m.r - dr;
        c = m.c - dc;
        while (Board::isInBounds(r, c) && board.at(r, c) == stone) {
            ++negStones;
            r -= dr;
            c -= dc;
        }
        const bool negOpen = Board::isInBounds(r, c) && board.isEmpty(r, c);
        int negGapStones = 0;
        if (negOpen) {
            int gr = r - dr;
            int gc = c - dc;
            while (Board::isInBounds(gr, gc) && board.at(gr, gc) == stone) {
                ++negGapStones;
                gr -= dr;
                gc -= dc;
            }
        }

        const int len = 1 + posStones + negStones;
        const int openEnds = (posOpen ? 1 : 0) + (negOpen ? 1 : 0);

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

        // Gapped four / gapped three potential through 1-empty-cell bridge.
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
    }

    return total;
}

int CandidateMoveGenerator::heuristicMoveScore(const Board& board, Move m,
                                               Stone sideToMove) const noexcept {
    const Stone opp = opposite(sideToMove);
    const bool ownForbidOverline = (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
    const bool oppForbidOverline = (opp == renjuChecker_.ruleConfig().forbiddenStone);

    const int attack = evaluateDirectionalPotential(board, m, sideToMove, ownForbidOverline);
    const int defend = evaluateDirectionalPotential(board, m, opp, oppForbidOverline);
    const int centerDist = std::max(std::abs(m.r - 7), std::abs(m.c - 7));
    const int centerBonus = (7 - centerDist) * 4;

    return attack + (defend * 9) / 10 + centerBonus;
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

    std::array<std::uint8_t, Board::kCellCount> mask{};
    int minR = 0;
    int maxR = -1;
    int minC = 0;
    int maxC = -1;
    buildProximityMask(board, mask, minR, maxR, minC, maxC);

    const Stone opp = opposite(sideToMove);
    const std::uint8_t ownAdjBit = (sideToMove == Stone::Black) ? kAdjBlack : kAdjWhite;
    const std::uint8_t oppAdjBit = (opp == Stone::Black) ? kAdjBlack : kAdjWhite;

    std::array<Move, 8> oppWins{};
    int oppWinCount = 0;

    // Stage 2 & 3 combined: check immediate win for sideToMove and collect opponent 4 threats.
    for (int r = minR; r <= maxR; ++r) {
        const int rowBase = r * Board::kSize;
        for (int c = minC; c <= maxC; ++c) {
            const std::uint8_t bits = mask[static_cast<std::size_t>(rowBase + c)];
            if ((bits & (ownAdjBit | oppAdjBit)) == 0U) {
                continue;
            }
            const Move m{r, c};
            if (!board.isEmpty(m)) {
                continue;
            }
            if ((bits & ownAdjBit) != 0U && winChecker_.wouldWin(board, m, sideToMove)) {
                outMoves[0] = ScoredMove{m, 1000000};
                outCount = 1;
                return TacticalStatus::ImmediateWin;
            }
            if ((bits & oppAdjBit) != 0U && winChecker_.wouldWin(board, m, opp)) {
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

    // Stage 4: Radius-2 empty cells in bounding box.
    const bool needForbiddenCheck =
        (!lazyForbiddenCheck) && (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);

    for (int r = minR; r <= maxR; ++r) {
        const int rowBase = r * Board::kSize;
        for (int c = minC; c <= maxC; ++c) {
            if ((mask[static_cast<std::size_t>(rowBase + c)] & kDistTwo) == 0U) {
                continue;
            }
            const Move m{r, c};
            if (!board.isEmpty(m)) {
                continue;
            }
            if (needForbiddenCheck && renjuChecker_.isForbidden(board, m, sideToMove)) {
                continue;
            }
            outMoves[static_cast<std::size_t>(outCount++)] =
                ScoredMove{m, heuristicMoveScore(board, m, sideToMove)};
        }
    }

    // Stage 5: Full-board legal fallback if radius-2 yielded nothing.
    if (outCount == 0) {
        for (int r = 0; r < Board::kSize; ++r) {
            for (int c = 0; c < Board::kSize; ++c) {
                const Move m{r, c};
                if (!board.isEmpty(m)) {
                    continue;
                }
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
            for (int c = 0; c < Board::kSize; ++c) {
                if (board.isEmpty(r, c)) {
                    outMoves[0] = ScoredMove{Move{r, c}, 0};
                    outCount = 1;
                    return TacticalStatus::Normal;
                }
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

    std::array<std::uint8_t, Board::kCellCount> mask{};
    int minR = 0;
    int maxR = -1;
    int minC = 0;
    int maxC = -1;
    buildProximityMask(board, mask, minR, maxR, minC, maxC);

    const Stone opp = opposite(sideToMove);
    const std::uint8_t ownAdjBit = (sideToMove == Stone::Black) ? kAdjBlack : kAdjWhite;
    const std::uint8_t oppAdjBit = (opp == Stone::Black) ? kAdjBlack : kAdjWhite;

    std::vector<Move> legalDefenses;

    // Stage 2 & 3: Immediate win for sideToMove, plus opponent immediate winning cells.
    for (int r = minR; r <= maxR; ++r) {
        const int rowBase = r * Board::kSize;
        for (int c = minC; c <= maxC; ++c) {
            const std::uint8_t bits = mask[static_cast<std::size_t>(rowBase + c)];
            if ((bits & (ownAdjBit | oppAdjBit)) == 0U) {
                continue;
            }
            const Move m{r, c};
            if (!board.isEmpty(m)) {
                continue;
            }
            if ((bits & ownAdjBit) != 0U && winChecker_.wouldWin(board, m, sideToMove)) {
                return {m};
            }
            if ((bits & oppAdjBit) != 0U && winChecker_.wouldWin(board, m, opp)) {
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
    for (int r = minR; r <= maxR; ++r) {
        const int rowBase = r * Board::kSize;
        for (int c = minC; c <= maxC; ++c) {
            if ((mask[static_cast<std::size_t>(rowBase + c)] & kDistTwo) == 0U) {
                continue;
            }
            const Move m{r, c};
            if (!board.isEmpty(m)) {
                continue;
            }
            if (!renjuChecker_.isForbidden(board, m, sideToMove)) {
                scored.push_back(ScoredMove{m, heuristicMoveScore(board, m, sideToMove)});
            }
        }
    }

    // Stage 5: Full-board legal fallback if radius-2 yielded no legal moves.
    if (scored.empty()) {
        for (int r = 0; r < Board::kSize; ++r) {
            for (int c = 0; c < Board::kSize; ++c) {
                const Move m{r, c};
                if (!board.isEmpty(m)) {
                    continue;
                }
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
