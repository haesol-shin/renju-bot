#include "omok/renju_rule_checker.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace omok {

namespace {

using Grid = std::array<Stone, kBoardCells>;

constexpr std::size_t gridIndex(int r, int c) noexcept {
    return static_cast<std::size_t>(r * kBoardSize + c);
}

inline Stone gridAt(const Grid& grid, int r, int c) noexcept {
    return grid[gridIndex(r, c)];
}

inline bool gridIsEmpty(const Grid& grid, int r, int c) noexcept {
    return Board::isInBounds(r, c) && grid[gridIndex(r, c)] == Stone::Empty;
}

class ScopedGridMove {
public:
    ScopedGridMove(Grid& grid, Move m, Stone s) noexcept : grid_(grid) {
        if (Board::isInBounds(m) && s != Stone::Empty) {
            idx_ = gridIndex(m.r, m.c);
            if (grid_[idx_] == Stone::Empty) {
                grid_[idx_] = s;
                placed_ = true;
            }
        }
    }

    ~ScopedGridMove() noexcept {
        if (placed_) {
            grid_[idx_] = Stone::Empty;
        }
    }

    ScopedGridMove(const ScopedGridMove&) = delete;
    ScopedGridMove& operator=(const ScopedGridMove&) = delete;

    bool placed() const noexcept { return placed_; }

private:
    Grid& grid_;
    std::size_t idx_ = 0;
    bool placed_ = false;
};

}  // namespace

ForbiddenType RenjuRuleChecker::checkForbidden(const Board& board, Move m,
                                               Stone stone) const noexcept {
    if (stone != config_.forbiddenStone) {
        return ForbiddenType::None;
    }
    if (!Board::isInBounds(m) || !board.isEmpty(m)) {
        return ForbiddenType::None;
    }

    // Zero-copy bitline 1st-pass filter before copying the 225-byte grid.
    const std::uint64_t sc = static_cast<std::uint64_t>(stone);
    bool hasExactFive = false;
    bool hasOverline = false;
    int threatAxes = 0;
    bool hasSingleAxisFourPotential = false;

    for (int dir = 0; dir < 4; ++dir) {
        const std::uint64_t w11 = board.window11(m.r, m.c, dir);

        int pos = 0;
        for (int off = 1; off <= 5; ++off) {
            if (((w11 >> ((off + 5) * 2)) & 0x3ULL) != sc) {
                break;
            }
            ++pos;
        }

        int neg = 0;
        for (int off = 1; off <= 5; ++off) {
            if (((w11 >> ((5 - off) * 2)) & 0x3ULL) != sc) {
                break;
            }
            ++neg;
        }

        const int runLen = 1 + pos + neg;
        if (runLen == 5) {
            hasExactFive = true;
        } else if (runLen >= 6) {
            hasOverline = true;
        }

        int axisCount = 0;
        for (int off = -4; off <= 4; ++off) {
            if (off != 0 && ((w11 >> ((off + 5) * 2)) & 0x3ULL) == sc) {
                ++axisCount;
            }
        }
        if (axisCount >= 2) {
            ++threatAxes;
        }
        if (axisCount >= 3) {
            hasSingleAxisFourPotential = true;
        }
    }

    if (hasExactFive) {
        return ForbiddenType::None;
    }
    if (hasOverline) {
        return ForbiddenType::Overline;
    }
    if (threatAxes < 2 && !hasSingleAxisFourPotential) {
        return ForbiddenType::None;
    }

    Grid work = board.grid();
    return checkForbiddenImpl(work, m, 0);
}

bool RenjuRuleChecker::isForbidden(const Board& board, Move m, Stone stone) const noexcept {
    return checkForbidden(board, m, stone) != ForbiddenType::None;
}

int RenjuRuleChecker::countConsecutive(const Grid& grid, Move m, int dr, int dc,
                                       Stone s) noexcept {
    int count = 1;

    int r = m.r + dr;
    int c = m.c + dc;
    while (Board::isInBounds(r, c) && gridAt(grid, r, c) == s) {
        ++count;
        r += dr;
        c += dc;
    }

    r = m.r - dr;
    c = m.c - dc;
    while (Board::isInBounds(r, c) && gridAt(grid, r, c) == s) {
        ++count;
        r -= dr;
        c -= dc;
    }

    return count;
}

int RenjuRuleChecker::countFoursOnLine(const Grid& grid, Move m, int dr, int dc,
                                       Stone s) noexcept {
    // Collect offsets k in [-4, 4] \ {0} where placing `s` at m + k*(dr, dc)
    // creates an EXACT 5-in-a-row along (dr, dc) that contains `m` (offset 0).
    std::array<int, 8> winningOffsets{};
    int count = 0;

    for (int k = -4; k <= 4; ++k) {
        if (k == 0) {
            continue;
        }
        const int pr = m.r + k * dr;
        const int pc = m.c + k * dc;
        if (!gridIsEmpty(grid, pr, pc)) {
            continue;
        }

        // Measure contiguous run of `s` containing `p` (at offset k) if `p` were `s`.
        int neg = 0;
        for (int step = 1; step <= 6; ++step) {
            const int nr = pr - step * dr;
            const int nc = pc - step * dc;
            if (!Board::isInBounds(nr, nc) || gridAt(grid, nr, nc) != s) {
                break;
            }
            ++neg;
        }

        int pos = 0;
        for (int step = 1; step <= 6; ++step) {
            const int nr = pr + step * dr;
            const int nc = pc + step * dc;
            if (!Board::isInBounds(nr, nc) || gridAt(grid, nr, nc) != s) {
                break;
            }
            ++pos;
        }

        const int leftOffset = k - neg;
        const int rightOffset = k + pos;
        const int runLen = rightOffset - leftOffset + 1;

        if (runLen == 5 && leftOffset <= 0 && rightOffset >= 0) {
            winningOffsets[static_cast<std::size_t>(count)] = k;
            ++count;
        }
    }

    if (count == 0) {
        return 0;
    }
    if (count == 1) {
        return 1;
    }
    if (count == 2 && (winningOffsets[1] - winningOffsets[0] == 5)) {
        // Strictly `.BBBB.` (one Open Four), NOT a double four.
        return 1;
    }
    // Two distinct fours on the same line (e.g. B.BBB.B, BB.BB.BB, BBB.B.BBB).
    return 2;
}

bool RenjuRuleChecker::makesOpenFourWithMove(const Grid& grid, Move origin, Move extra, int dr,
                                             int dc, Stone s) noexcept {
    // Assumes `origin` already contains `s`, `extra` is currently empty on `grid`,
    // and `extra` lies on the line through `origin` along (dr, dc).
    // Check if treating `extra` as `s` forms a Straight Open Four: `[!s] . s s s s . [!s]`
    // containing both `origin` and `extra`.
    auto cellAtOffset = [&](int offset) noexcept -> Stone {
        const int r = origin.r + offset * dr;
        const int c = origin.c + offset * dc;
        if (!Board::isInBounds(r, c)) {
            return Stone::Empty;  // handled separately with in-bounds check
        }
        if (r == extra.r && c == extra.c) {
            return s;
        }
        return gridAt(grid, r, c);
    };

    auto inBoundsOffset = [&](int offset) noexcept -> bool {
        const int r = origin.r + offset * dr;
        const int c = origin.c + offset * dc;
        return Board::isInBounds(r, c);
    };

    // Find contiguous run of `s` containing offset 0 (origin).
    int left = 0;
    while (inBoundsOffset(left - 1) && cellAtOffset(left - 1) == s) {
        --left;
    }
    int right = 0;
    while (inBoundsOffset(right + 1) && cellAtOffset(right + 1) == s) {
        ++right;
    }

    // Must contain `extra` as well (compute extra's offset along (dr, dc)).
    const int extraOffset = (dr != 0) ? ((extra.r - origin.r) / dr) : ((extra.c - origin.c) / dc);
    if (extraOffset < left || extraOffset > right) {
        return false;
    }

    // Must be exactly 4 consecutive stones.
    if (right - left + 1 != 4) {
        return false;
    }

    // Both immediate outer cells must be in bounds and empty.
    if (!inBoundsOffset(left - 1) || cellAtOffset(left - 1) != Stone::Empty) {
        return false;
    }
    if (!inBoundsOffset(right + 1) || cellAtOffset(right + 1) != Stone::Empty) {
        return false;
    }

    // Neither end extension may create an overline (so cells at left-2 and right+2 must NOT be `s`).
    if (inBoundsOffset(left - 2) && cellAtOffset(left - 2) == s) {
        return false;
    }
    if (inBoundsOffset(right + 2) && cellAtOffset(right + 2) == s) {
        return false;
    }

    return true;
}

bool RenjuRuleChecker::hasValidOpenThreeOnLine(Grid& work, Move m, int dr, int dc, Stone s,
                                               int depth) const noexcept {
    // Check all candidate cells `p = m + k*(dr, dc)` with k in [-3, 3] \ {0}
    // that could turn `m`'s stones into an Open Four containing `m`.
    for (int k = -3; k <= 3; ++k) {
        if (k == 0) {
            continue;
        }
        const Move p{m.r + k * dr, m.c + k * dc};
        if (!gridIsEmpty(work, p.r, p.c)) {
            continue;
        }
        if (!makesOpenFourWithMove(work, m, p, dr, dc, s)) {
            continue;
        }

        // Verify recursively that `p` itself is NOT a forbidden move for `s`.
        bool pForbidden = false;
        if (depth < kMaxForbiddenRecursionDepth) {
            pForbidden = (checkForbiddenImpl(work, p, depth + 1) != ForbiddenType::None);
        }
        if (!pForbidden) {
            // At least one legal completion point exists on this line => count 1 open three.
            return true;
        }
    }
    return false;
}

ForbiddenType RenjuRuleChecker::checkForbiddenImpl(Grid& work, Move m, int depth) const noexcept {
    const Stone s = config_.forbiddenStone;
    ScopedGridMove guard(work, m, s);
    if (!guard.placed()) {
        return ForbiddenType::None;
    }

    // 1. Exact 5 priority: if any direction has exact 5, it is a legal winning move.
    bool hasOverline = false;
    for (const auto& [dr, dc] : kDirections) {
        const int len = countConsecutive(work, m, dr, dc, s);
        if (len == 5) {
            return ForbiddenType::None;
        }
        if (len >= 6) {
            hasOverline = true;
        }
    }

    // 2. Overline (>= 6).
    if (hasOverline) {
        return ForbiddenType::Overline;
    }

    // 3. Double Four (4-4).
    int totalFours = 0;
    for (const auto& [dr, dc] : kDirections) {
        totalFours += countFoursOnLine(work, m, dr, dc, s);
        if (totalFours >= 2) {
            return ForbiddenType::DoubleFour;
        }
    }

    // 4. Double Three (3-3) with recursive false-double-three check.
    int totalOpenThrees = 0;
    for (const auto& [dr, dc] : kDirections) {
        if (hasValidOpenThreeOnLine(work, m, dr, dc, s, depth)) {
            ++totalOpenThrees;
            if (totalOpenThrees >= 2) {
                return ForbiddenType::DoubleThree;
            }
        }
    }

    return ForbiddenType::None;
}

}  // namespace omok
