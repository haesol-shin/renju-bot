#include "omok/opening_book.hpp"

#include <array>
#include <cstddef>
#include <string_view>

namespace omok {

namespace {

using Line = OpeningBook::Line;

// Square notation: column A..O, row 1..15 (row 1 at the bottom), H8 = centre. The internal
// (r, c) is 0-based with r = 15 - row, so H8 = (7, 7) and "up" on a printed board is r - 1.
// Only the relative geometry matters: the book matches under all 8 D4 symmetries.
constexpr Move parseSquare(std::string_view tok) {
    const int col = tok[0] - 'A';
    int row = 0;
    for (std::size_t i = 1; i < tok.size(); ++i) {
        row = row * 10 + (tok[i] - '0');
    }
    return Move{kBoardSize - row, col};
}

// "H8 H9 I9 > I8": space separated history (Black first), then the reply after '>'.
constexpr Line parseLine(std::string_view spec) {
    Line line{};
    bool afterArrow = false;
    std::size_t i = 0;
    while (i < spec.size()) {
        if (spec[i] == ' ') {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < spec.size() && spec[j] != ' ') {
            ++j;
        }
        const std::string_view tok = spec.substr(i, j - i);
        if (tok == ">") {
            afterArrow = true;
        } else if (afterArrow) {
            line.reply = parseSquare(tok);
        } else {
            line.history[static_cast<std::size_t>(line.len++)] = parseSquare(tok);
        }
        i = j;
    }
    return line;
}

// Book lines: external opening theory (see sources per group). Positions use the 26 RIF
// opening patterns as drawn by ljrenju: Black H8; White H9 (direct) or I9 (indirect).
//   RIF/RenjuNet openings: https://www.renju.net/openings/ , https://renju.se/rif/opening/opening.htm
//   ljrenju KtG tables (stone letters a, b.. are the page's recommended order):
//     D1 d01, D2 d02, D4 d04, D8 d08, D9 d09, I3 i03, I7 i07, I12 i12 under
//     https://www.ljrenju.com/croom/<pattern>/<pattern>.htm (e.g. .../d04/d04.htm)
// Lines marked "engine" come from this project's own long-think verification
// (docs/experiments/008-exp010-search-book.md) and have no external source.
// Only moves read off a diagram/text coordinate are listed; unclear ones were left out.
constexpr std::array kSpecs = std::to_array<std::string_view>({
    // ---- 3rd stone (Black): steer to a sure-win pattern. ------------------------------
    // Direct: D4 Kagetsu (H8-H9-I9), sure win. https://www.ljrenju.com/croom/d04/d04.htm
    "H8 H9 > I9",
    // Indirect: I7 Hogetsu (H8-I9-I7), sure win. https://www.ljrenju.com/croom/i07/i07.htm
    "H8 I9 > I7",

    // ---- 4th stone (White): replies to the 3rd stone of the 26 patterns. ---------------
    // D1 Kansei H8-H9-H10: W4 I9 (or its mirror G9) is the strongest. d01.htm
    "H8 H9 H10 > I9",
    // D2 Keigetsu H8-H9-I10: W4 I9 (a, "tsuru no sukago"). d02.htm; engine d12 agrees
    "H8 H9 I10 > I9",
    // D4 Kagetsu H8-H9-I9: W4 I8 is the strongest defence (KtG 1600k). d04.htm
    "H8 H9 I9 > I8",
    // H8-H9-I8: engine d13
    "H8 H9 I8 > G8",
    // D8 Shogetsu H8-H9-H7: W4 H6 (tenchi-dome), the most common. d08.htm
    "H8 H9 H7 > H6",
    // D9 Kyugetsu H8-H9-I7: W4 G9 is the only strong defence. d09.htm
    "H8 H9 I7 > G9",
    // H8-H9-J9: engine d13
    "H8 H9 J9 > I10",
    // I3 Kosei H8-I9-J8: W4 I8 (a). i03.htm; engine d13 agrees
    "H8 I9 J8 > I8",
    // H8-I9-J7: engine d13
    "H8 I9 J7 > J8",
    // I7 Hogetsu H8-I9-I7: W4 G9 is the strongest defence (KtG 1346k). i07.htm
    "H8 I9 I7 > G9",
    // I12 Meigetsu H8-I9-G6: W4 I7 (a, strongest per KataGo). i12.htm
    "H8 I9 G6 > I7",

    // ---- 5th stone (Black) after D4 Kagetsu + W4: the page's recommended point "a". ----
    // https://www.ljrenju.com/croom/d04/d04.htm (diagrams d041000..d047233)
    "H8 H9 I9 I8 > J7",
    "H8 H9 I9 G7 > J8",
    "H8 H9 I9 J10 > I7",
    "H8 H9 I9 I7 > J10",
    "H8 H9 I9 G8 > J10",
    "H8 H9 I9 J7 > I8",
    "H8 H9 I9 I10 > G7",
    "H8 H9 I9 G9 > G7",
    "H8 H9 I9 K10 > G7",
    "H8 H9 I9 G10 > J7",

    // ---- 5th stone (Black) after I7 Hogetsu + W4 (diagrams i070000..i0715000). ---------
    // https://www.ljrenju.com/croom/i07/i07.htm
    "H8 I9 I7 G9 > J7",
    "H8 I9 I7 J6 > G9",
    "H8 I9 I7 J8 > J6",
    "H8 I9 I7 H6 > G9",
    "H8 I9 I7 H7 > J6",
    "H8 I9 I7 G8 > G9",
    "H8 I9 I7 J9 > H7",
    "H8 I9 I7 G10 > G9",
    "H8 I9 I7 I8 > G9",
    "H8 I9 I7 H9 > G9",

    // ---- 6th stone (White) in the main lines. ------------------------------------------
    // D4 W4 I8, B5 J7: W6 I7 (strong). https://www.ljrenju.com/croom/d04/d04ca.htm
    "H8 H9 I9 I8 J7 > I7",
    // I7 W4 G9, B5 J7: W6 G7 (KtG best defence). https://www.ljrenju.com/croom/i07/i07aa.htm
    "H8 I9 I7 G9 J7 > G7",

    // ---- 7th stone (Black): answers to the main-line 6th stones. ----------------------
    // D4 W4 I8, B5 J7. https://www.ljrenju.com/croom/d04/d04ca.htm
    "H8 H9 I9 I8 J7 G7 > K7",
    "H8 H9 I9 I8 J7 J6 > K7",
    "H8 H9 I9 I8 J7 H7 > L7",
    // I7 W4 G9, B5 J7. https://www.ljrenju.com/croom/i07/i07aa.htm
    "H8 I9 I7 G9 J7 G7 > J8",
    "H8 I9 I7 G9 J7 G8 > J9",
});

template <std::size_t N>
constexpr std::array<Line, N> parseAll(const std::array<std::string_view, N>& specs) {
    std::array<Line, N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        out[i] = parseLine(specs[i]);
    }
    return out;
}

constexpr auto kBookLines = parseAll(kSpecs);

// Compile-time sanity: starts at H8, every cell on the board and used once.
constexpr bool linesWellFormed() {
    for (const Line& line : kBookLines) {
        if (line.len < 2 || line.len >= OpeningBook::kMaxBookMoves ||
            !(line.history[0] == Move{OpeningBook::kCenter, OpeningBook::kCenter}) ||
            !line.reply.isValid()) {
            return false;
        }
        for (int i = 0; i <= line.len; ++i) {
            const Move a = (i < line.len) ? line.history[static_cast<std::size_t>(i)] : line.reply;
            if (!a.isValid()) {
                return false;
            }
            for (int j = 0; j < i; ++j) {
                if (a == line.history[static_cast<std::size_t>(j)]) {
                    return false;
                }
            }
        }
    }
    return true;
}
static_assert(linesWellFormed(), "opening book line is malformed or reuses a cell");

}  // namespace

Move OpeningBook::transform(Move m, int t) noexcept {
    int dr = m.r - kCenter;
    int dc = m.c - kCenter;
    if ((t & 4) != 0) {
        dc = -dc;  // reflect first
    }
    for (int i = 0; i < (t & 3); ++i) {
        const int nr = dc;  // rotate 90 degrees: (dr, dc) -> (dc, -dr)
        const int nc = -dr;
        dr = nr;
        dc = nc;
    }
    return Move{kCenter + dr, kCenter + dc};
}

Move OpeningBook::inverseTransform(Move m, int t) noexcept {
    // D4 acts freely on a point with 0 != |dr| != |dc| != 0, so this probe identifies the
    // unique inverse symmetry u of t.
    const Move probe{kCenter + 1, kCenter + 3};
    const Move image = transform(probe, t);
    for (int u = 0; u < kSymmetryCount; ++u) {
        if (transform(image, u) == probe) {
            return transform(m, u);
        }
    }
    return m;
}

std::span<const OpeningBook::Line> OpeningBook::lines() noexcept {
    return std::span<const Line>(kBookLines);
}

Move OpeningBook::lookup(const Board& board) const noexcept {
    const int count = board.moveCount();
    if (count >= kMaxBookMoves) {
        return kInvalidMove;
    }

    if (count == 0) {
        return Move{kCenter, kCenter};
    }

    const auto& history = board.history();

    if (count == 1) {
        const Move first = history.front().move;
        // Classical strong indirect (diagonal) Renju response to tengen.
        if (first == Move{kCenter, kCenter}) {
            return Move{kCenter - 1, kCenter - 1};
        }
        // Against an off-center opening, step diagonally adjacent toward the centre.
        const int dr = (first.r <= kCenter) ? 1 : -1;
        const int dc = (first.c <= kCenter) ? 1 : -1;
        return Move{first.r + dr, first.c + dc};
    }

    // Table lines assume standard Black-first alternating history.
    for (int i = 0; i < count; ++i) {
        const Stone expected = (i % 2 == 0) ? Stone::Black : Stone::White;
        if (history[static_cast<std::size_t>(i)].stone != expected) {
            return kInvalidMove;
        }
    }

    // Table lines: match the history under each D4 image, answer through the inverse image.
    for (const Line& line : kBookLines) {
        if (line.len != count) {
            continue;
        }
        for (int t = 0; t < kSymmetryCount; ++t) {
            bool match = true;
            for (int i = 0; i < count; ++i) {
                if (transform(history[static_cast<std::size_t>(i)].move, t) !=
                    line.history[static_cast<std::size_t>(i)]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                return inverseTransform(line.reply, t);
            }
        }
    }
    return kInvalidMove;
}

Move OpeningBook::choose(const Board& board, Stone sideToMove,
                         const RenjuRuleChecker& renjuChecker) const noexcept {
    const Move m = lookup(board);
    if (m.isValid() && board.isEmpty(m) && !renjuChecker.isForbidden(board, m, sideToMove)) {
        return m;
    }
    // Fallback for off-center openings whose diagonal reply is unavailable: take the centre.
    if (board.moveCount() == 1) {
        const Move centre{kCenter, kCenter};
        if (board.isEmpty(centre) && !renjuChecker.isForbidden(board, centre, sideToMove)) {
            return centre;
        }
    }
    return kInvalidMove;
}

}  // namespace omok
