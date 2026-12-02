#include "omok/pattern4.hpp"

#include <cstddef>

namespace omok::pattern4 {

namespace {

using Cells = std::array<std::uint8_t, 11>;  // 0 empty, 1 own, 2 blocked
constexpr int kCenter = 5;

// Maximal run of own stones containing `idx` inside the window. A run touching the window edge
// necessarily has >= 6 stones when it contains the centre, so truncation never changes the
// five / overline decision for runs through the centre.
inline void runOf(const Cells& v, int idx, int& left, int& right) noexcept {
    left = idx;
    while (left > 0 && v[static_cast<std::size_t>(left - 1)] == 1U) {
        --left;
    }
    right = idx;
    while (right < 10 && v[static_cast<std::size_t>(right + 1)] == 1U) {
        ++right;
    }
}

inline bool isFiveRun(int len, bool forbid) noexcept {
    return len == 5 || (!forbid && len >= 5);
}

// Number of empty cells whose filling yields a five whose run also contains the centre.
// `z0`/`z1` receive the first two such cells.
int fiveCells(Cells& v, bool forbid, int& z0, int& z1) noexcept {
    int count = 0;
    z0 = -1;
    z1 = -1;
    for (int y = 0; y <= 10; ++y) {
        if (y == kCenter || v[static_cast<std::size_t>(y)] != 0U) {
            continue;
        }
        v[static_cast<std::size_t>(y)] = 1U;
        int l = 0;
        int r = 0;
        runOf(v, y, l, r);
        v[static_cast<std::size_t>(y)] = 0U;
        if (l <= kCenter && kCenter <= r && isFiveRun(r - l + 1, forbid)) {
            if (count == 0) {
                z0 = y;
            } else if (count == 1) {
                z1 = y;
            }
            ++count;
        }
    }
    return count;
}

}  // namespace

LineClass LineLut::classifyCells(Cells v, bool forbid) noexcept {
    v[kCenter] = 1U;

    int l = 0;
    int r = 0;
    runOf(v, kCenter, l, r);
    const int len = r - l + 1;
    if (isFiveRun(len, forbid)) {
        return LineClass::Five;
    }
    if (forbid && len >= 6) {
        return LineClass::Overline;
    }

    int ownCount = 0;
    for (const std::uint8_t cell : v) {
        ownCount += (cell == 1U) ? 1 : 0;
    }

    if (ownCount >= 3) {
        int z0 = -1;
        int z1 = -1;
        const int n5 = fiveCells(v, forbid, z0, z1);
        if (n5 >= 2) {
            return (n5 == 2 && z1 - z0 == 5) ? LineClass::Flex4 : LineClass::Double4;
        }
        if (n5 == 1) {
            return LineClass::Block4;
        }

        bool flex3 = false;
        bool block3 = false;
        for (int y = 0; y <= 10 && !flex3; ++y) {
            if (y == kCenter || v[static_cast<std::size_t>(y)] != 0U) {
                continue;
            }
            v[static_cast<std::size_t>(y)] = 1U;
            bool overline = false;
            if (forbid) {
                int yl = 0;
                int yr = 0;
                runOf(v, y, yl, yr);
                overline = (yl <= kCenter && kCenter <= yr && (yr - yl + 1) >= 6);
            }
            int a = -1;
            int b = -1;
            const int n = overline ? 0 : fiveCells(v, forbid, a, b);
            v[static_cast<std::size_t>(y)] = 0U;
            if (n >= 2 && (!forbid || (n == 2 && b - a == 5))) {
                flex3 = true;  // black: only a true open four; white: any in-line double five point
            } else if (n >= 1) {
                block3 = true;
            }
        }
        if (flex3) {
            return (len >= 3) ? LineClass::Flex3 : LineClass::Flex3Gap;
        }
        if (block3) {
            return LineClass::Block3;
        }
    }

    if (ownCount >= 2) {
        // Flex2: a free 6-cell segment holding the centre in its inner four cells and >= 2 own
        // stones there (room for an open three).
        for (int s = 1; s <= 4; ++s) {
            bool free6 = true;
            for (int i = s; i <= s + 5; ++i) {
                free6 = free6 && v[static_cast<std::size_t>(i)] != 2U;
            }
            if (!free6) {
                continue;
            }
            int inner = 0;
            for (int i = s + 1; i <= s + 4; ++i) {
                inner += (v[static_cast<std::size_t>(i)] == 1U) ? 1 : 0;
            }
            if (inner >= 2) {
                return LineClass::Flex2;
            }
        }
        // Block2: a free 5-cell window through the centre with >= 2 own stones.
        for (int s = 1; s <= 5; ++s) {
            bool free5 = true;
            int own = 0;
            for (int i = s; i <= s + 4; ++i) {
                free5 = free5 && v[static_cast<std::size_t>(i)] != 2U;
                own += (v[static_cast<std::size_t>(i)] == 1U) ? 1 : 0;
            }
            if (free5 && own >= 2) {
                return LineClass::Block2;
            }
        }
    }
    return LineClass::None;
}

LineLut::LineLut(Stone stone, bool forbidOverline) noexcept
    : ownCode_(stone == Stone::Black ? 1ULL : 2ULL), forbid_(forbidOverline) {
    for (unsigned half = 0; half < 1024U; ++half) {
        unsigned idx = 0;
        unsigned weight = 1;
        for (unsigned k = 0; k < 5U; ++k) {
            const std::uint64_t cell = (half >> (2U * k)) & 0x3U;
            const unsigned digit = (cell == 0ULL) ? 0U : (cell == ownCode_ ? 1U : 2U);
            idx += digit * weight;
            weight *= 3U;
        }
        half_[half] = static_cast<std::uint8_t>(idx);
    }
    for (unsigned half = 0; half < 256U; ++half) {
        unsigned idx = 0;
        unsigned weight = 1;
        for (unsigned k = 0; k < 4U; ++k) {
            const std::uint64_t cell = (half >> (2U * k)) & 0x3U;
            const unsigned digit = (cell == 0ULL) ? 0U : (cell == ownCode_ ? 1U : 2U);
            idx += digit * weight;
            weight *= 3U;
        }
        half4_[half] = static_cast<std::uint8_t>(idx);
    }
    for (unsigned a = 0; a < 81U; ++a) {
        for (unsigned b = 0; b < 81U; ++b) {
            // Offsets -4..-1 from `a`, centre (own), offsets +1..+4 from `b` (base-3 digits).
            std::array<unsigned, 9> v{};
            unsigned ta = a;
            unsigned tb = b;
            for (std::size_t k = 0; k < 4U; ++k) {
                v[k] = ta % 3U;
                v[5U + k] = tb % 3U;
                ta /= 3U;
                tb /= 3U;
            }
            v[4] = 1U;
            bool maybe = false;
            for (std::size_t s = 0; s <= 4U && !maybe; ++s) {
                unsigned own = 0;
                bool blocked = false;
                for (std::size_t i = s; i < s + 5U; ++i) {
                    blocked = blocked || v[i] == 2U;
                    own += (v[i] == 1U) ? 1U : 0U;
                }
                maybe = !blocked && own >= 3U;
            }
            maybe_[a * 81U + b] = maybe ? 1U : 0U;
        }
    }
    for (auto& slot : cls_) {
        slot.store(kUnset, std::memory_order_relaxed);
    }
}

std::uint8_t LineLut::fill(unsigned key) const noexcept {
    Cells v{};
    unsigned a = key / 243U;
    unsigned b = key % 243U;
    for (std::size_t k = 0; k < 5U; ++k) {
        v[k] = static_cast<std::uint8_t>(a % 3U);
        v[6U + k] = static_cast<std::uint8_t>(b % 3U);
        a /= 3U;
        b /= 3U;
    }
    const auto cls = static_cast<std::uint8_t>(classifyCells(v, forbid_));
    cls_[key].store(cls, std::memory_order_relaxed);
    return cls;
}

const LineLut& LineLut::get(Stone stone, bool forbidOverline) noexcept {
    static const LineLut kLuts[4] = {
        LineLut(Stone::Black, false),
        LineLut(Stone::Black, true),
        LineLut(Stone::White, false),
        LineLut(Stone::White, true),
    };
    const std::size_t idx = (stone == Stone::White ? 2U : 0U) + (forbidOverline ? 1U : 0U);
    return kLuts[idx];
}

CellGradeLut::CellGradeLut(bool forbidden) noexcept {
    for (unsigned pack = 0; pack < 4096U; ++pack) {
        int nFive = 0;
        int nOverline = 0;
        int nFlex4 = 0;
        int nDouble4 = 0;
        int nBlock4 = 0;
        int nFlex3 = 0;
        for (int d = 0; d < 4; ++d) {
            switch (dirCode(static_cast<DirPack>(pack), d)) {
                case 1: ++nFlex3; break;
                case 2: ++nBlock4; break;
                case 3: ++nFlex4; break;
                case 4: ++nDouble4; break;
                case 5: ++nFive; break;
                case 6: ++nOverline; break;
                default: break;
            }
        }

        Grade g = Grade::None;
        bool maybe33 = false;
        if (nFive > 0) {
            g = Grade::Five;
        } else if (forbidden) {
            const int fours = nFlex4 + nBlock4 + 2 * nDouble4;
            maybe33 = nFlex3 >= 2;
            if (nOverline > 0 || fours >= 2) {
                g = Grade::Forbidden;
                maybe33 = false;
            } else if (nFlex4 == 1) {
                g = Grade::Flex4;
            } else if (nBlock4 == 1) {
                g = (nFlex3 >= 2) ? Grade::ThreeThree : (nFlex3 == 1 ? Grade::FourThree : Grade::Block4);
            } else if (nFlex3 >= 2) {
                g = Grade::ThreeThree;
            } else if (nFlex3 == 1) {
                g = Grade::Flex3;
            }
        } else {
            if (nFlex4 > 0 || nDouble4 > 0) {
                g = Grade::Flex4;
            } else if (nBlock4 >= 2) {
                g = Grade::FourFour;
            } else if (nBlock4 == 1) {
                g = (nFlex3 >= 1) ? Grade::FourThree : Grade::Block4;
            } else if (nFlex3 >= 2) {
                g = Grade::ThreeThree;
            } else if (nFlex3 == 1) {
                g = Grade::Flex3;
            }
        }
        entries_[pack] = static_cast<std::uint8_t>(static_cast<std::uint8_t>(g) |
                                                   (maybe33 ? kMaybeDoubleThree : 0U));
    }
}

const CellGradeLut& CellGradeLut::get(bool forbidden) noexcept {
    static const CellGradeLut kTables[2] = {CellGradeLut(false), CellGradeLut(true)};
    return kTables[forbidden ? 1 : 0];
}

Grade gradeOfCell(const Board& board, Move m, Stone stone, bool forbidden) noexcept {
    if (!board.isEmpty(m) || (stone != Stone::Black && stone != Stone::White)) {
        return Grade::None;
    }
    const LineLut& lut = LineLut::get(stone, forbidden);
    return CellGradeLut::gradeOf(CellGradeLut::get(forbidden).entry(packCell(board, m.r, m.c, lut)));
}

void countCells(const Board& board, bool blackForbidden, bool whiteForbidden, CellCounts& black,
                CellCounts& white) noexcept {
    black = CellCounts{};
    white = CellCounts{};
    const LineLut& bl = LineLut::get(Stone::Black, blackForbidden);
    const LineLut& wl = LineLut::get(Stone::White, whiteForbidden);
    const CellGradeLut& bg = CellGradeLut::get(blackForbidden);
    const CellGradeLut& wg = CellGradeLut::get(whiteForbidden);
    for (int r = 0; r < Board::kSize; ++r) {
        for (int c = 0; c < Board::kSize; ++c) {
            if (!board.isEmpty(r, c)) {
                continue;
            }
            const Grade gb = CellGradeLut::gradeOf(bg.entry(packCell(board, r, c, bl)));
            const Grade gw = CellGradeLut::gradeOf(wg.entry(packCell(board, r, c, wl)));
            if (gb != Grade::None) {
                ++black.n[static_cast<std::size_t>(gb)];
            }
            if (gw != Grade::None) {
                ++white.n[static_cast<std::size_t>(gw)];
            }
        }
    }
}

}  // namespace omok::pattern4
