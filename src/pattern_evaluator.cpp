#include "omok/pattern_evaluator.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace omok {

namespace {

struct StoneRun {
    int start = 0;
    int end = 0;
    int len = 0;
};

bool canExtendWithoutOverline(const Stone* line, int len, int pos, int beyondPos, Stone stone,
                              bool forbidOverline) noexcept {
    if (pos < 0 || pos >= len || line[pos] != Stone::Empty) {
        return false;
    }
    if (forbidOverline && beyondPos >= 0 && beyondPos < len && line[beyondPos] == stone) {
        return false;
    }
    return true;
}

int countFreeSpaceLeft(const Stone* line, int start, Stone opp) noexcept {
    int count = 0;
    for (int i = start - 1; i >= 0 && line[i] != opp; --i) {
        ++count;
    }
    return count;
}

int countFreeSpaceRight(const Stone* line, int len, int end, Stone opp) noexcept {
    int count = 0;
    for (int i = end + 1; i < len && line[i] != opp; ++i) {
        ++count;
    }
    return count;
}

}  // namespace

int PatternEvaluator::centerBonus(int r, int c) noexcept {
    const int dist = std::max(std::abs(r - 7), std::abs(c - 7));
    return (7 - dist) * 2;
}

void PatternEvaluator::scanLine(const Stone* line, int len, Stone stone, bool forbidOverline,
                                PatternCounts& counts) noexcept {
    if (len < 5) {
        return;
    }

    const Stone opp = opposite(stone);

    std::array<StoneRun, 8> runs{};
    std::array<bool, 8> used{};
    int runCount = 0;

    int i = 0;
    while (i < len) {
        if (line[i] != stone) {
            ++i;
            continue;
        }
        const int start = i;
        while (i < len && line[i] == stone) {
            ++i;
        }
        const int end = i - 1;
        runs[static_cast<std::size_t>(runCount)] = StoneRun{start, end, end - start + 1};
        ++runCount;
    }

    if (runCount == 0) {
        return;
    }

    // 1. Check five-in-a-row and straight fours.
    for (int r = 0; r < runCount; ++r) {
        const StoneRun& run = runs[static_cast<std::size_t>(r)];
        if (run.len >= 5) {
            if (!forbidOverline || run.len == 5) {
                ++counts.five;
            }
            used[static_cast<std::size_t>(r)] = true;
        } else if (run.len == 4) {
            const bool leftOpen = canExtendWithoutOverline(line, len, run.start - 1, run.start - 2,
                                                           stone, forbidOverline);
            const bool rightOpen = canExtendWithoutOverline(line, len, run.end + 1, run.end + 2,
                                                            stone, forbidOverline);
            if (leftOpen && rightOpen) {
                ++counts.openFour;
            } else if (leftOpen || rightOpen) {
                ++counts.closedFour;
            }
            used[static_cast<std::size_t>(r)] = true;
        }
    }

    // 2a. Check 1-gap broken fours (B.BBB, BB.BB, BBB.B) first.
    for (int r = 0; r + 1 < runCount; ++r) {
        const std::size_t idxA = static_cast<std::size_t>(r);
        const std::size_t idxB = static_cast<std::size_t>(r + 1);
        const StoneRun& a = runs[idxA];
        const StoneRun& b = runs[idxB];

        if (b.start != a.end + 2 || line[a.end + 1] != Stone::Empty) {
            continue;
        }

        const int combined = a.len + b.len;
        if (combined == 4 || (!forbidOverline && combined >= 4)) {
            ++counts.closedFour;
            used[idxA] = true;
            used[idxB] = true;
        }
    }

    // 2b. Check 1-gap OPEN threes (B.BB, BB.B) before closed threes so an overlapping
    //     closed three (e.g., B W . W W . W .) cannot shadow a genuine open three.
    for (int r = 0; r + 1 < runCount; ++r) {
        const std::size_t idxA = static_cast<std::size_t>(r);
        const std::size_t idxB = static_cast<std::size_t>(r + 1);
        if (used[idxA] || used[idxB]) {
            continue;
        }
        const StoneRun& a = runs[idxA];
        const StoneRun& b = runs[idxB];

        if (b.start != a.end + 2 || line[a.end + 1] != Stone::Empty || (a.len + b.len) != 3) {
            continue;
        }

        const bool leftOpen =
            canExtendWithoutOverline(line, len, a.start - 1, a.start - 2, stone, forbidOverline);
        const bool rightOpen =
            canExtendWithoutOverline(line, len, b.end + 1, b.end + 2, stone, forbidOverline);
        if (leftOpen && rightOpen) {
            ++counts.openThree;
            used[idxA] = true;
            used[idxB] = true;
        }
    }

    // 2c. Check remaining 1-gap CLOSED threes.
    for (int r = 0; r + 1 < runCount; ++r) {
        const std::size_t idxA = static_cast<std::size_t>(r);
        const std::size_t idxB = static_cast<std::size_t>(r + 1);
        if (used[idxA] || used[idxB]) {
            continue;
        }
        const StoneRun& a = runs[idxA];
        const StoneRun& b = runs[idxB];

        if (b.start != a.end + 2 || line[a.end + 1] != Stone::Empty || (a.len + b.len) != 3) {
            continue;
        }

        const bool leftOpen =
            canExtendWithoutOverline(line, len, a.start - 1, a.start - 2, stone, forbidOverline);
        const bool rightOpen =
            canExtendWithoutOverline(line, len, b.end + 1, b.end + 2, stone, forbidOverline);
        if (leftOpen || rightOpen) {
            ++counts.closedThree;
            used[idxA] = true;
            used[idxB] = true;
        }
    }

    // 3. Check remaining unused continuous runs (3s and 2s).
    for (int r = 0; r < runCount; ++r) {
        const std::size_t idx = static_cast<std::size_t>(r);
        if (used[idx]) {
            continue;
        }
        const StoneRun& run = runs[idx];
        const int freeLeft = countFreeSpaceLeft(line, run.start, opp);
        const int freeRight = countFreeSpaceRight(line, len, run.end, opp);
        if (freeLeft + run.len + freeRight < 5) {
            continue;
        }

        if (run.len == 3) {
            const bool leftEmpty = (run.start - 1 >= 0 && line[run.start - 1] == Stone::Empty);
            const bool rightEmpty = (run.end + 1 < len && line[run.end + 1] == Stone::Empty);

            bool leftMakesOpenFour = false;
            if (leftEmpty && canExtendWithoutOverline(line, len, run.start - 2, run.start - 3,
                                                      stone, forbidOverline) &&
                canExtendWithoutOverline(line, len, run.end + 1, run.end + 2, stone,
                                         forbidOverline)) {
                leftMakesOpenFour = true;
            }

            bool rightMakesOpenFour = false;
            if (rightEmpty &&
                canExtendWithoutOverline(line, len, run.end + 2, run.end + 3, stone,
                                         forbidOverline) &&
                canExtendWithoutOverline(line, len, run.start - 1, run.start - 2, stone,
                                         forbidOverline)) {
                rightMakesOpenFour = true;
            }

            if (leftMakesOpenFour || rightMakesOpenFour) {
                ++counts.openThree;
            } else if (leftEmpty || rightEmpty) {
                ++counts.closedThree;
            }
            used[idx] = true;
        } else if (run.len == 2) {
            const bool leftEmpty = (run.start - 1 >= 0 && line[run.start - 1] == Stone::Empty);
            const bool rightEmpty = (run.end + 1 < len && line[run.end + 1] == Stone::Empty);
            if (leftEmpty && rightEmpty && (freeLeft + 2 + freeRight >= 6)) {
                ++counts.openTwo;
            } else if (leftEmpty || rightEmpty) {
                ++counts.closedTwo;
            }
            used[idx] = true;
        }
    }

    // 4. Check 1-gap open twos (B.B) from remaining singletons.
    for (int r = 0; r + 1 < runCount; ++r) {
        const std::size_t idxA = static_cast<std::size_t>(r);
        const std::size_t idxB = static_cast<std::size_t>(r + 1);
        if (used[idxA] || used[idxB]) {
            continue;
        }
        const StoneRun& a = runs[idxA];
        const StoneRun& b = runs[idxB];
        if (a.len == 1 && b.len == 1 && b.start == a.end + 2 && line[a.end + 1] == Stone::Empty) {
            const int freeLeft = countFreeSpaceLeft(line, a.start, opp);
            const int freeRight = countFreeSpaceRight(line, len, b.end, opp);
            if (freeLeft + 3 + freeRight >= 5) {
                if (freeLeft >= 1 && freeRight >= 1 && (freeLeft + 3 + freeRight >= 6)) {
                    ++counts.openTwo;
                } else {
                    ++counts.closedTwo;
                }
                used[idxA] = true;
                used[idxB] = true;
            }
        }
    }

    // 5. Check 2-gap open twos (B..B) from remaining unused singletons.
    for (int r = 0; r + 1 < runCount; ++r) {
        const std::size_t idxA = static_cast<std::size_t>(r);
        const std::size_t idxB = static_cast<std::size_t>(r + 1);
        if (used[idxA] || used[idxB]) {
            continue;
        }
        const StoneRun& a = runs[idxA];
        const StoneRun& b = runs[idxB];
        if (a.len == 1 && b.len == 1 && b.start == a.end + 3 &&
            line[a.end + 1] == Stone::Empty && line[a.end + 2] == Stone::Empty) {
            const int freeLeft = countFreeSpaceLeft(line, a.start, opp);
            const int freeRight = countFreeSpaceRight(line, len, b.end, opp);
            if (freeLeft >= 1 && freeRight >= 1 && (freeLeft + 4 + freeRight >= 6)) {
                ++counts.closedTwo;
                used[idxA] = true;
                used[idxB] = true;
            }
        }
    }
}

int PatternEvaluator::scoreSide(const PatternCounts& own, const PatternCounts& opp,
                                int ownCenterBonus, int oppCenterBonus) noexcept {
    // Hand-crafted domain heuristic weights (100% pure algorithmic constants, no ML/NN).
    if (own.five > 0) {
        return kWinScore;
    }
    if (opp.five > 0) {
        return -kWinScore;
    }

    // Immediate tactical tempo checks (`own` is the side to move).
    if (own.openFour > 0 || own.closedFour > 0) {
        // Side to move has a 4 and can complete 5 immediately.
        return 250000 + own.openFour * 5000 + own.closedFour * 2000;
    }

    if (opp.openFour > 0 || opp.closedFour >= 2) {
        // Opponent has an unstoppable 4 threat on next move.
        return -200000 - opp.openFour * 5000 - opp.closedFour * 2000;
    }

    int score = ownCenterBonus - oppCenterBonus;

    // If opponent has a single closed four, own must defend immediately (tempo penalty).
    if (opp.closedFour == 1) {
        score -= 12000;
    } else if (own.openThree > 0) {
        // Opponent has no 4; side to move can promote an open three to an unstoppable open four.
        score += 35000;
    }

    // Base pattern values.
    score += own.openFour * 50000;
    score += own.closedFour * 4500;
    score += own.openThree * 4200;
    score += own.closedThree * 650;
    score += own.openTwo * 480;
    score += own.closedTwo * 85;

    score -= opp.openFour * 45000;
    score -= opp.closedFour * 4200;
    score -= opp.openThree * 3600;
    score -= opp.closedThree * 550;
    score -= opp.openTwo * 400;
    score -= opp.closedTwo * 75;

    // Fork / combo bonuses.
    if (own.closedFour >= 1 && own.openThree >= 1) {
        score += 14000;
    }
    if (own.openThree >= 2) {
        score += 11000;
    }
    if (own.openThree >= 1 && own.closedThree >= 1) {
        score += 1200;
    }
    if (own.openTwo >= 2) {
        score += 600;
    }

    if (opp.closedFour >= 1 && opp.openThree >= 1) {
        score -= 13000;
    }
    if (opp.openThree >= 2) {
        score -= 10000;
    }
    if (opp.openThree >= 1 && opp.closedThree >= 1) {
        score -= 1000;
    }
    if (opp.openTwo >= 2) {
        score -= 500;
    }

    // Combo cells (4-3; white 3-3 / 4-4): a cell where playing creates two threats at once.
    // Own to move with no own open three (that carries the larger open-three bonus): the combo
    // is a forced win only while the opponent has no counter-play (no three or four of its own;
    // otherwise the bonus made counter-four defences look winning in tactical tests).
    // Opponent combos: one or two cells are not penalised (the side to move can occupy one and the
    // search sees the rest); three or more cannot be covered by a single move.
    if constexpr (pattern4::kEnableComboCellEval) {
        if (own.comboCells > 0 && own.openThree == 0 && opp.openThree == 0 &&
            opp.closedThree == 0 && opp.closedFour == 0) {
            score += 15000;
        }
        if (opp.comboCells >= 3) {
            score -= 4500;
        }
    }

    return score;
}

int PatternEvaluator::scoreSideForColor(const PatternCounts& own, const PatternCounts& opp,
                                        int ownCenterBonus, int oppCenterBonus, Stone ownStone,
                                        Stone forbiddenStone) noexcept {
    if (ownCenterBonus == 0 && oppCenterBonus == 0 && own.five == 0 && opp.five == 0 &&
        own.openFour == 0 && opp.openFour == 0 && own.closedFour == 0 && opp.closedFour == 0 &&
        own.openThree == 0 && opp.openThree == 0 && own.closedThree == 0 && opp.closedThree == 0 &&
        own.openTwo == 0 && opp.openTwo == 0 && own.closedTwo == 0 && opp.closedTwo == 0) {
        return 0;
    }
    const int base = scoreSide(own, opp, ownCenterBonus, oppCenterBonus);
    if (std::abs(base) >= 150000) {
        return base;
    }

    int score = base + 300;  // Side-to-move tempo bonus.
    if (forbiddenStone != Stone::Empty && ownStone != Stone::Empty) {
        if (ownStone == forbiddenStone) {
            if (own.openThree >= 2) {
                score -= 1500;
            }
            if (opp.openThree >= 2) {
                score -= 2000;
            }
        } else {
            if (own.openThree >= 2) {
                score += 2000;
            }
            if (opp.openThree >= 2) {
                score += 1200;
            }
        }
    }

    return score;
}

void PatternEvaluator::applyCellThreats(PatternCounts& counts, const pattern4::CellCounts& cells,
                                        bool forbiddenColour) noexcept {
    if constexpr (pattern4::kEnableEffectiveThree) {
        // A three is "open" only if some legal cell turns it into an open four. Dead threes
        // and (Black) false threes whose four point is forbidden degrade to closed threes.
        if (cells.count(pattern4::Grade::Flex4) == 0) {
            counts.closedThree += counts.openThree;
            counts.openThree = 0;
        } else if (counts.openThree == 0) {
            counts.openThree = 1;
        }
    }
    if constexpr (pattern4::kEnableComboCellEval) {
        counts.comboCells = cells.comboCells(forbiddenColour);
    }
}

int PatternEvaluator::evaluate(const Board& board, Stone perspective) const {
    if (perspective == Stone::Empty) {
        return 0;
    }

    PatternCounts blackCounts{};
    PatternCounts whiteCounts{};
    std::array<Stone, Board::kSize> buf{};

    const bool blackForbid = (Stone::Black == config_.forbiddenStone);
    const bool whiteForbid = (Stone::White == config_.forbiddenStone);

    // 1. Horizontal lines (15)
    for (int r = 0; r < Board::kSize; ++r) {
        for (int c = 0; c < Board::kSize; ++c) {
            buf[static_cast<std::size_t>(c)] = board.at(r, c);
        }
        scanLine(buf.data(), Board::kSize, Stone::Black, blackForbid, blackCounts);
        scanLine(buf.data(), Board::kSize, Stone::White, whiteForbid, whiteCounts);
    }

    // 2. Vertical lines (15)
    for (int c = 0; c < Board::kSize; ++c) {
        for (int r = 0; r < Board::kSize; ++r) {
            buf[static_cast<std::size_t>(r)] = board.at(r, c);
        }
        scanLine(buf.data(), Board::kSize, Stone::Black, blackForbid, blackCounts);
        scanLine(buf.data(), Board::kSize, Stone::White, whiteForbid, whiteCounts);
    }

    // 3. Main diagonals (\) with length >= 5
    for (int startCol = 0; startCol <= Board::kSize - 5; ++startCol) {
        int len = 0;
        for (int r = 0, c = startCol; r < Board::kSize && c < Board::kSize; ++r, ++c) {
            buf[static_cast<std::size_t>(len++)] = board.at(r, c);
        }
        scanLine(buf.data(), len, Stone::Black, blackForbid, blackCounts);
        scanLine(buf.data(), len, Stone::White, whiteForbid, whiteCounts);
    }
    for (int startRow = 1; startRow <= Board::kSize - 5; ++startRow) {
        int len = 0;
        for (int r = startRow, c = 0; r < Board::kSize && c < Board::kSize; ++r, ++c) {
            buf[static_cast<std::size_t>(len++)] = board.at(r, c);
        }
        scanLine(buf.data(), len, Stone::Black, blackForbid, blackCounts);
        scanLine(buf.data(), len, Stone::White, whiteForbid, whiteCounts);
    }

    // 4. Anti-diagonals (/) with length >= 5
    for (int startCol = 4; startCol < Board::kSize; ++startCol) {
        int len = 0;
        for (int r = 0, c = startCol; r < Board::kSize && c >= 0; ++r, --c) {
            buf[static_cast<std::size_t>(len++)] = board.at(r, c);
        }
        scanLine(buf.data(), len, Stone::Black, blackForbid, blackCounts);
        scanLine(buf.data(), len, Stone::White, whiteForbid, whiteCounts);
    }
    for (int startRow = 1; startRow <= Board::kSize - 5; ++startRow) {
        int len = 0;
        for (int r = startRow, c = Board::kSize - 1; r < Board::kSize && c >= 0; ++r, --c) {
            buf[static_cast<std::size_t>(len++)] = board.at(r, c);
        }
        scanLine(buf.data(), len, Stone::Black, blackForbid, blackCounts);
        scanLine(buf.data(), len, Stone::White, whiteForbid, whiteCounts);
    }

    // Center proximity tie-breaker.
    int blackCenter = 0;
    int whiteCenter = 0;
    for (int r = 0; r < Board::kSize; ++r) {
        for (int c = 0; c < Board::kSize; ++c) {
            const Stone s = board.at(r, c);
            if (s == Stone::Empty) {
                continue;
            }
            const int bonus = centerBonus(r, c);
            if (s == Stone::Black) {
                blackCenter += bonus;
            } else {
                whiteCenter += bonus;
            }
        }
    }

    if constexpr (pattern4::kEnableCellTable) {
        pattern4::CellCounts blackCells{};
        pattern4::CellCounts whiteCells{};
        pattern4::countCells(board, blackForbid, whiteForbid, blackCells, whiteCells);
        applyCellThreats(blackCounts, blackCells, blackForbid);
        applyCellThreats(whiteCounts, whiteCells, whiteForbid);
    }

    if (perspective == Stone::Black) {
        return scoreSideForColor(blackCounts, whiteCounts, blackCenter, whiteCenter, Stone::Black,
                                 config_.forbiddenStone);
    }
    return scoreSideForColor(whiteCounts, blackCounts, whiteCenter, blackCenter, Stone::White,
                             config_.forbiddenStone);
}

}  // namespace omok
