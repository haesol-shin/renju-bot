#include "omok/move_features.hpp"

#include <algorithm>
#include <cstdlib>

#include "omok/pattern4.hpp"

namespace omok {
namespace {
using pattern4::LineClass;

void addClass(ThreatCounts& counts, LineClass cls) {
    switch (cls) {
        case LineClass::Five: ++counts.five; break;
        case LineClass::Flex4: ++counts.flex4; break;
        case LineClass::Double4:
        case LineClass::Block4: ++counts.block4; break;
        case LineClass::Flex3:
        case LineClass::Flex3Gap: ++counts.flex3; break;
        case LineClass::Block3: ++counts.block3; break;
        case LineClass::Flex2: ++counts.flex2; break;
        case LineClass::Overline: ++counts.overline; break;
        default: break;
    }
}

void accumulate(ThreatCounts& total, const ThreatCounts& part) {
    total.five += part.five;
    total.flex4 += part.flex4;
    total.block4 += part.block4;
    total.flex3 += part.flex3;
    total.block3 += part.block3;
    total.flex2 += part.flex2;
    total.overline += part.overline;
}

int chebyshev(Move a, Move b) { return std::max(std::abs(a.r - b.r), std::abs(a.c - b.c)); }
}  // namespace

MoveFeatures describeMove(const Board& board, const RenjuRuleChecker& rules, Stone side, Move m) {
    MoveFeatures f{};
    if (!board.isEmpty(m)) return f;
    f.valid = true;
    const Stone opp = opposite(side);
    const Stone forbiddenStone = rules.ruleConfig().forbiddenStone;
    const auto& ownLut = pattern4::LineLut::get(side, side == forbiddenStone);
    const auto& oppLut = pattern4::LineLut::get(opp, opp == forbiddenStone);
    for (int d = 0; d < 4; ++d) {
        const std::uint64_t w = board.window11(m.r, m.c, d);
        const auto di = static_cast<std::size_t>(d);
        addClass(f.own[di], ownLut.classify(w));
        addClass(f.removed[di], oppLut.classify(w));
        accumulate(f.ownTotal, f.own[di]);
        accumulate(f.removedTotal, f.removed[di]);
    }
    const int fours = f.ownTotal.fours();
    f.fourThree = fours >= 1 && f.ownTotal.flex3 >= 1;
    f.threeThree = f.ownTotal.flex3 >= 2;
    f.fourFour = fours >= 2;
    if (side == forbiddenStone) f.forbidden = rules.checkForbidden(board, m, side);
    if (opp == forbiddenStone) f.opponentForbiddenHere = rules.isForbidden(board, m, opp);
    const auto& history = board.history();
    if (!history.empty()) f.distLast1 = chebyshev(m, history.back().move);
    if (history.size() >= 2) f.distLast2 = chebyshev(m, history[history.size() - 2].move);
    return f;
}

}  // namespace omok
