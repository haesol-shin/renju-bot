#include "omok/vcf_search.hpp"
#include "omok/dfpn_search.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace omok {

namespace {

constexpr std::uint64_t kVcfTimeCheckMask = 255ULL;  // Check steady_clock every 256 VCF nodes.
constexpr std::uint64_t kVctTimeCheckMask = 7ULL;    // VCT nodes are far heavier: every 8 nodes.

// True when some axis through empty cell `m` holds >= 3 `side` stones within offsets -4..+4.
bool hasThreeInWindow(const Board& board, Move m, Stone side) noexcept {
    const bool isBlack = (side == Stone::Black);
    for (int dir = 0; dir < 4; ++dir) {
        const std::uint64_t u = board.window11(m.r, m.c, dir) >> 2U;
        const std::uint64_t own =
            isBlack ? (u & ~(u >> 1U) & 0x15555ULL) : ((u >> 1U) & ~u & 0x15555ULL);
        if (std::popcount(own) >= 3) {
            return true;
        }
    }
    return false;
}

void appendUniqueLegal(const Board& board, const RenjuRuleChecker& renju, Stone side, Move m,
                       std::vector<Move>& out) {
    if (!m.isValid() || !board.isEmpty(m)) {
        return;
    }
    if (renju.isForbidden(board, m, side)) {
        return;
    }
    if (std::find(out.begin(), out.end(), m) == out.end()) {
        out.push_back(m);
    }
}

}  // namespace

VcfSearcher::VcfSearcher(const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker)
    : winChecker_(winChecker),
      renjuChecker_(renjuChecker),
      failCache_(kFailCacheSize),
      candBuf_(kMaxVcfPlies * kMaxFourCands),
      vctBuf_(static_cast<std::size_t>(kVctMaxLevel) * static_cast<std::size_t>(kBoardCells)),
      dfpnSearcher_(std::make_unique<DfpnVctSearcher>(*this, winChecker, renjuChecker)) {}

VcfSearcher::~VcfSearcher() = default;

void VcfSearcher::newTurn() noexcept {
    ++generation_;
    if (generation_ == 0U) {
        std::fill(failCache_.begin(), failCache_.end(), FailEntry{});
        generation_ = 1U;
    }
    if (dfpnSearcher_ != nullptr) {
        dfpnSearcher_->newTurn();
    }
}

bool VcfSearcher::checkAbort() noexcept {
    if (timedOut_ || nodeLimitHit_) {
        return true;
    }
    if (maxNodes_ > 0ULL && nodes_ >= maxNodes_) {
        nodeLimitHit_ = true;
        return true;
    }
    if (deadline_ != TimePoint{} && (nodes_ & timeCheckMask_) == 0ULL) {
        if (Clock::now() >= deadline_) {
            timedOut_ = true;
            return true;
        }
    }
    return false;
}

bool VcfSearcher::probeFailCache(std::uint64_t key, int remainingPlies) const noexcept {
    const std::size_t idx = static_cast<std::size_t>(key) & (kFailCacheSize - 1U);
    const FailEntry& entry = failCache_[idx];
    return entry.generation == generation_ && entry.key == key &&
           static_cast<int>(entry.failedRemainingPlies) >= remainingPlies;
}

void VcfSearcher::storeFailCache(std::uint64_t key, int remainingPlies) noexcept {
    const std::size_t idx = static_cast<std::size_t>(key) & (kFailCacheSize - 1U);
    FailEntry& entry = failCache_[idx];
    const std::uint8_t clamped =
        static_cast<std::uint8_t>(std::clamp(remainingPlies, 0, kMaxVcfPlies));
    if (entry.generation != generation_ || entry.key != key ||
        clamped > entry.failedRemainingPlies) {
        entry.key = key;
        entry.generation = generation_;
        entry.failedRemainingPlies = clamped;
    }
}

MoveThreatInfo VcfSearcher::analyzeMoveThreats(const Board& board, Move m, Stone attacker,
                                               bool forbidOverline) noexcept {
    MoveThreatInfo info{};
    if (!m.isValid() || !board.isEmpty(m) || attacker == Stone::Empty) {
        return info;
    }

    const Stone opp = opposite(attacker);
    const bool attackerIsBlack = (attacker == Stone::Black);

    for (int dirIdx = 0; dirIdx < 4; ++dirIdx) {
        // Exact skip: every pattern below (five, four, three) needs >= 2 own stones in +-4.
        const std::uint64_t wu = board.window11(m.r, m.c, dirIdx) >> 2U;
        const std::uint64_t ownBits =
            attackerIsBlack ? (wu & ~(wu >> 1U) & 0x15555ULL) : ((wu >> 1U) & ~wu & 0x15555ULL);
        if (std::popcount(ownBits) < 2) {
            continue;
        }
        const auto& [dr, dc] = kDirections[static_cast<std::size_t>(dirIdx)];
        std::array<Stone, 13> line{};
        int countIn4 = 0;
        int countIn3 = 0;

        for (int offset = -6; offset <= 6; ++offset) {
            const std::size_t idx = static_cast<std::size_t>(offset + 6);
            if (offset == 0) {
                line[idx] = attacker;
            } else {
                const int nr = m.r + offset * dr;
                const int nc = m.c + offset * dc;
                line[idx] = Board::isInBounds(nr, nc) ? board.at(nr, nc) : opp;
            }
            if (line[idx] == attacker) {
                if (offset >= -4 && offset <= 4) {
                    ++countIn4;
                }
                if (offset >= -3 && offset <= 3) {
                    ++countIn3;
                }
            }
        }

        // Check immediate 5 / overline through center (index 6).
        int left = 6;
        while (left > 0 && line[static_cast<std::size_t>(left - 1)] == attacker) {
            --left;
        }
        int right = 6;
        while (right < 12 && line[static_cast<std::size_t>(right + 1)] == attacker) {
            ++right;
        }
        const int runLen = right - left + 1;
        if (runLen == 5 || (!forbidOverline && runLen >= 5)) {
            info.isImmediateWin = true;
            return info;
        }
        if (forbidOverline && runLen > 5) {
            info.isOverline = true;
            continue;
        }

        // Check for four threats (empty cell within offset -4..+4 that completes winning 5).
        int lineThreats = 0;
        if (countIn4 >= 4) {
            for (int k = 2; k <= 10; ++k) {
                if (k == 6 || line[static_cast<std::size_t>(k)] != Stone::Empty) {
                    continue;
                }
                line[static_cast<std::size_t>(k)] = attacker;

                int l = 6;
                while (l > 0 && line[static_cast<std::size_t>(l - 1)] == attacker) {
                    --l;
                }
                int r = 6;
                while (r < 12 && line[static_cast<std::size_t>(r + 1)] == attacker) {
                    ++r;
                }
                if (k >= l && k <= r) {
                    const int len = r - l + 1;
                    if (len == 5 || (!forbidOverline && len >= 5)) {
                        const int offset = k - 6;
                        const Move threatCell{m.r + offset * dr, m.c + offset * dc};
                        if (info.threatCount < 2) {
                            info.threats[static_cast<std::size_t>(info.threatCount)] = threatCell;
                        }
                        ++info.threatCount;
                        ++lineThreats;
                    }
                }

                line[static_cast<std::size_t>(k)] = Stone::Empty;
            }
        }

        // Lightweight open-three detector for move-ordering priority (favors 4-3 forks!).
        if (lineThreats == 0 && countIn3 >= 3) {
            if (runLen == 3 && left >= 2 && right <= 10 &&
                line[static_cast<std::size_t>(left - 1)] == Stone::Empty &&
                line[static_cast<std::size_t>(right + 1)] == Stone::Empty &&
                (line[static_cast<std::size_t>(left - 2)] == Stone::Empty ||
                 line[static_cast<std::size_t>(right + 2)] == Stone::Empty)) {
                ++info.openThreeCount;
            } else if (runLen <= 2 && left >= 2 && right <= 10) {
                // Broken open three (B.BB or BB.B)
                const bool leftBridge =
                    (line[static_cast<std::size_t>(left - 1)] == Stone::Empty &&
                     line[static_cast<std::size_t>(left - 2)] == attacker);
                const bool rightBridge =
                    (line[static_cast<std::size_t>(right + 1)] == Stone::Empty &&
                     line[static_cast<std::size_t>(right + 2)] == attacker);
                if (leftBridge || rightBridge) {
                    ++info.openThreeCount;
                }
            }
        }
    }

    if (info.isOverline) {
        info.threatCount = 0;
    }

    return info;
}

bool VcfSearcher::isForbiddenPointTrap(const Board& board, Move m, Stone attacker) const {
    const Stone defender = opposite(attacker);
    if (defender != renjuChecker_.ruleConfig().forbiddenStone) {
        return false;
    }
    const bool attackerForbidOverline = (attacker == renjuChecker_.ruleConfig().forbiddenStone);
    const MoveThreatInfo info = analyzeMoveThreats(board, m, attacker, attackerForbidOverline);
    if (info.isImmediateWin || info.threatCount != 1) {
        return false;
    }

    Board copy = board;
    if (!copy.makeMove(m, attacker)) {
        return false;
    }
    return renjuChecker_.isForbidden(copy, info.threats[0], defender);
}

int VcfSearcher::fiveCellsAround(const Board& board, Move last, Stone stone,
                                 std::array<Move, 2>& out) const noexcept {
    out = {kInvalidMove, kInvalidMove};
    if (!last.isValid() || stone == Stone::Empty) {
        return 0;
    }
    const bool exactFive = (stone == renjuChecker_.ruleConfig().forbiddenStone);
    int found = 0;

    for (const auto& [dr, dc] : kDirections) {
        for (int offset = -4; offset <= 4; ++offset) {
            if (offset == 0) {
                continue;
            }
            const int pr = last.r + offset * dr;
            const int pc = last.c + offset * dc;
            if (!Board::isInBounds(pr, pc) || !board.isEmpty(pr, pc)) {
                continue;
            }

            int count = 1;
            int r = pr + dr;
            int c = pc + dc;
            while (Board::isInBounds(r, c) && board.at(r, c) == stone) {
                ++count;
                r += dr;
                c += dc;
            }
            r = pr - dr;
            c = pc - dc;
            while (Board::isInBounds(r, c) && board.at(r, c) == stone) {
                ++count;
                r -= dr;
                c -= dc;
            }

            if (exactFive ? count == 5 : count >= 5) {
                const Move p{pr, pc};
                if (found == 0) {
                    out[0] = p;
                    found = 1;
                } else if (!(out[0] == p)) {
                    out[1] = p;
                    return 2;
                }
            }
        }
    }
    return found;
}

bool VcfSearcher::createdImmediateWinThreat(const Board& board, Move lastMove,
                                            Stone stone) const noexcept {
    std::array<Move, 2> cells{};
    return fiveCellsAround(board, lastMove, stone, cells) > 0;
}

bool VcfSearcher::hasImmediateWin(const Board& board, Stone side, Move& outWinMove) const noexcept {
    outWinMove = kInvalidMove;
    if (side == Stone::Empty || board.moveCount() < 4) {
        return false;
    }

    for (int r = 0; r < kBoardSize; ++r) {
        unsigned int mask =
            static_cast<unsigned int>(board.emptyRowMask(r) & board.adjRowMask(side, r));
        while (mask != 0U) {
            const int c = std::countr_zero(mask);
            mask &= (mask - 1U);
            const Move m{r, c};
            if (winChecker_.wouldWin(board, m, side)) {
                outWinMove = m;
                return true;
            }
        }
    }
    return false;
}

int VcfSearcher::generateFourCandidates(const Board& board, Stone attacker,
                                        Move lastAttackerMove,
                                        VcfCandidate* outCands) const noexcept {
    const bool forbidOverline = (attacker == renjuChecker_.ruleConfig().forbiddenStone);
    int count = 0;

    for (int r = 0; r < kBoardSize; ++r) {
        unsigned int mask =
            static_cast<unsigned int>(board.emptyRowMask(r) & board.dist2RowMask(r));
        while (mask != 0U) {
            const int c = std::countr_zero(mask);
            mask &= (mask - 1U);
            const Move m{r, c};

            // A four needs >= 3 own stones inside the +-4 window of some axis: cheap exact
            // pre-filter (bitline popcount) before the full per-axis threat analysis.
            if (!hasThreeInWindow(board, m, attacker)) {
                continue;
            }

            const MoveThreatInfo info = analyzeMoveThreats(board, m, attacker, forbidOverline);
            if (!info.isImmediateWin && info.threatCount == 0) {
                continue;
            }

            int priority = 0;
            if (info.isImmediateWin) {
                priority = 1000000;
            } else if (info.threatCount >= 2) {
                priority = 500000;
            } else {
                priority = 10000 + info.openThreeCount * 4000;
                if (lastAttackerMove.isValid()) {
                    const int dist = std::max(std::abs(m.r - lastAttackerMove.r),
                                              std::abs(m.c - lastAttackerMove.c));
                    priority += std::max(0, 8 - dist) * 200;
                }
                const int centerDist = std::max(std::abs(m.r - 7), std::abs(m.c - 7));
                priority += (7 - centerDist) * 10;
            }

            outCands[count++] = VcfCandidate{m, info, priority};
        }
    }

    return count;
}

std::vector<Move> VcfSearcher::collectFourCreatingMoves(const Board& board, Stone side) const {
    std::vector<Move> moves;
    if (side == Stone::Empty || board.moveCount() < 3) {
        return moves;
    }

    std::vector<VcfCandidate> cands(kMaxFourCands);
    const int count = generateFourCandidates(board, side, kInvalidMove, cands.data());
    moves.reserve(static_cast<std::size_t>(count));

    for (int i = 0; i < count; ++i) {
        const VcfCandidate& cand = cands[static_cast<std::size_t>(i)];
        if (cand.info.isImmediateWin || !renjuChecker_.isForbidden(board, cand.move, side)) {
            moves.push_back(cand.move);
        }
    }
    return moves;
}

bool VcfSearcher::playFour(Board& board, Stone attacker, Move m, const MoveThreatInfo& info,
                           int ply, int maxPlies, std::array<Move, kMaxVcfPlies>& outPv,
                           int& outPvLen, std::array<Move, 2>& outFinalThreats,
                           int& outFinalThreatCount) {
    const Stone defender = opposite(attacker);
    const bool attackerIsForbiddenColor = (attacker == renjuChecker_.ruleConfig().forbiddenStone);
    const bool defenderIsForbiddenColor = (defender == renjuChecker_.ruleConfig().forbiddenStone);

    // The defender is forced to play `def` (unique five cell of the single four).
    const Move def = info.threats[0];
    if (!def.isValid() || !board.isEmpty(def)) {
        return false;
    }
    if (!board.makeMove(m, attacker)) {
        return false;
    }

    // White forbidden-point trap: the unique defense cell `def` is forbidden for Black.
    // RenjuRuleChecker::isForbidden checks exact-5 priority first, so `true` guarantees Black
    // can neither win on `def` nor legally block it.
    if (defenderIsForbiddenColor && renjuChecker_.isForbidden(board, def, defender)) {
        board.unmakeMove();
        outPv[static_cast<std::size_t>(ply)] = m;
        outPvLen = ply + 1;
        outFinalThreats = {def, kInvalidMove};
        outFinalThreatCount = 1;
        return true;
    }

    // If no further attacker ply remains after the defender's forced block, this cannot win.
    if (ply + 2 >= maxPlies || ply + 2 >= kMaxVcfPlies) {
        board.unmakeMove();
        return false;
    }
    if (!board.makeMove(def, defender)) {
        board.unmakeMove();
        return false;
    }

    bool won = false;
    if (!winChecker_.checkWin(board, def, defender)) {
        std::array<Move, 2> counter{};
        const int counterCount = fiveCellsAround(board, def, defender, counter);
        if (counterCount == 0) {
            won = searchRecursive(board, attacker, ply + 2, maxPlies, m, outPv, outPvLen,
                                  outFinalThreats, outFinalThreatCount);
        } else if (counterCount == 1) {
            // The forced block made a defender four: the attacker must block its unique five
            // cell `g`, and continues only if that block is itself a four (or better).
            const Move g = counter[0];
            if (!(attackerIsForbiddenColor && renjuChecker_.isForbidden(board, g, attacker))) {
                const MoveThreatInfo gi =
                    analyzeMoveThreats(board, g, attacker, attackerIsForbiddenColor);
                if (gi.isImmediateWin) {
                    outPv[static_cast<std::size_t>(ply + 2)] = g;
                    outPvLen = ply + 3;
                    outFinalThreats = {kInvalidMove, kInvalidMove};
                    outFinalThreatCount = 0;
                    won = true;
                } else if (gi.threatCount >= 2) {
                    outPv[static_cast<std::size_t>(ply + 2)] = g;
                    outPvLen = ply + 3;
                    outFinalThreats = gi.threats;
                    outFinalThreatCount = 2;
                    won = true;
                } else if (gi.threatCount == 1) {
                    won = playFour(board, attacker, g, gi, ply + 2, maxPlies, outPv, outPvLen,
                                   outFinalThreats, outFinalThreatCount);
                }
            }
        }
    }

    board.unmakeMove();
    board.unmakeMove();
    if (won) {
        outPv[static_cast<std::size_t>(ply)] = m;
        outPv[static_cast<std::size_t>(ply + 1)] = def;
    }
    return won;
}

bool VcfSearcher::searchRecursive(Board& board, Stone attacker, int ply, int maxPlies,
                                  Move lastAttackerMove, std::array<Move, kMaxVcfPlies>& outPv,
                                  int& outPvLen, std::array<Move, 2>& outFinalThreats,
                                  int& outFinalThreatCount) {
    ++nodes_;
    if (ply + 1 > maxDepthReached_) {
        maxDepthReached_ = ply + 1;
    }
    if (checkAbort()) {
        return false;
    }

    const int remaining = maxPlies - ply;
    if (remaining <= 0 || ply >= kMaxVcfPlies || board.isFull()) {
        return false;
    }

    const std::uint64_t hashKey = board.hashForSide(attacker);
    if (probeFailCache(hashKey, remaining)) {
        return false;
    }

    VcfCandidate* const cands = &candBuf_[static_cast<std::size_t>(ply) * kMaxFourCands];
    const int candCount = generateFourCandidates(board, attacker, lastAttackerMove, cands);
    if (candCount == 0) {
        storeFailCache(hashKey, remaining);
        return false;
    }

    std::sort(cands, cands + candCount,
              [](const VcfCandidate& a, const VcfCandidate& b) { return a.priority > b.priority; });

    const bool attackerIsForbiddenColor =
        (attacker == renjuChecker_.ruleConfig().forbiddenStone);

    for (int i = 0; i < candCount; ++i) {
        if (checkAbort()) {
            return false;
        }

        const VcfCandidate& cand = cands[static_cast<std::size_t>(i)];

        // 1. Immediate 5-in-a-row win (exact-5 priority beats forbidden rules).
        if (cand.info.isImmediateWin) {
            outPv[static_cast<std::size_t>(ply)] = cand.move;
            outPvLen = ply + 1;
            outFinalThreats = {kInvalidMove, kInvalidMove};
            outFinalThreatCount = 0;
            return true;
        }

        // 2. Enforce Black forbidden move legality (3-3, 4-4, overline).
        if (attackerIsForbiddenColor && renjuChecker_.isForbidden(board, cand.move, attacker)) {
            continue;
        }

        // 3. Legal open four or White double four -> unstoppable win!
        if (cand.info.threatCount >= 2) {
            outPv[static_cast<std::size_t>(ply)] = cand.move;
            outPvLen = ply + 1;
            outFinalThreats = cand.info.threats;
            outFinalThreatCount = 2;
            return true;
        }

        // 4. Single four: defender is forced to play `def = cand.info.threats[0]`.
        if (playFour(board, attacker, cand.move, cand.info, ply, maxPlies, outPv, outPvLen,
                     outFinalThreats, outFinalThreatCount)) {
            return true;
        }
        if (timedOut_ || nodeLimitHit_) {
            return false;
        }
    }

    if (!timedOut_ && !nodeLimitHit_) {
        storeFailCache(hashKey, remaining);
    }
    return false;
}

VcfResult VcfSearcher::findWinningVcf(const Board& board, Stone attacker,
                                      const VcfLimits& limits) {
    Board copy = board;
    return findWinningVcfInPlace(copy, attacker, limits);
}

VcfResult VcfSearcher::findWinningVcfInPlace(Board& board, Stone attacker,
                                             const VcfLimits& limits) {
    VcfResult res{};
    if (attacker == Stone::Empty || board.isFull() || board.moveCount() < 3) {
        return res;
    }

    deadline_ = limits.deadline;
    maxNodes_ = limits.maxNodes;
    nodes_ = 0ULL;
    maxDepthReached_ = 0;
    timedOut_ = false;
    nodeLimitHit_ = false;
    timeCheckMask_ = kVcfTimeCheckMask;

    if (deadline_ != TimePoint{} && Clock::now() >= deadline_) {
        res.timedOut = true;
        return res;
    }

    // 1. Immediate win check for attacker.
    Move immediateWin = kInvalidMove;
    if (hasImmediateWin(board, attacker, immediateWin)) {
        res.found = true;
        res.firstMove = immediateWin;
        res.pv = {immediateWin};
        res.nodes = 1ULL;
        res.maxDepthReached = 1;
        return res;
    }

    // 2. Safety guard: if opponent ALREADY has an immediate 5-in-a-row threat,
    // attacker cannot ignore it with a non-winning 4!
    Move oppWin = kInvalidMove;
    if (hasImmediateWin(board, opposite(attacker), oppWin)) {
        res.nodes = 1ULL;
        return res;
    }

    const int targetMaxPlies = std::clamp(limits.maxPlies, 1, kMaxVcfPlies);

    // Stepped iterative deepening prefers shorter VCFs (e.g., 4-ply 4-3 fork over 16-ply line)
    // while reusing the per-turn Zobrist failed-node cache across iterations.
    std::array<int, 5> stages = {4, 8, 12, 16, targetMaxPlies};
    int prevStage = 0;

    for (const int rawStage : stages) {
        const int stage = std::min(rawStage, targetMaxPlies);
        if (stage <= prevStage) {
            continue;
        }
        prevStage = stage;

        std::array<Move, kMaxVcfPlies> pvBuf{};
        int pvLen = 0;
        std::array<Move, 2> finalThreats = {kInvalidMove, kInvalidMove};
        int finalThreatCount = 0;

        if (searchRecursive(board, attacker, 0, stage, kInvalidMove, pvBuf, pvLen, finalThreats,
                            finalThreatCount)) {
            res.found = true;
            res.firstMove = (pvLen > 0) ? pvBuf[0] : kInvalidMove;
            res.pv.assign(pvBuf.begin(), pvBuf.begin() + pvLen);
            res.finalThreats = finalThreats;
            res.finalThreatCount = finalThreatCount;
            res.nodes = nodes_;
            res.maxDepthReached = maxDepthReached_;
            res.timedOut = timedOut_;
            res.nodeLimitHit = nodeLimitHit_;
            return res;
        }

        if (timedOut_ || nodeLimitHit_) {
            break;
        }
    }

    res.nodes = nodes_;
    res.maxDepthReached = maxDepthReached_;
    res.timedOut = timedOut_;
    res.nodeLimitHit = nodeLimitHit_;
    return res;
}

OpponentVcfAnalysis VcfSearcher::analyzeOpponentVcf(const Board& board, Stone defender,
                                                    const VcfLimits& limits) {
    OpponentVcfAnalysis analysis{};
    if (defender == Stone::Empty || board.isFull() || board.moveCount() < 3) {
        return analysis;
    }

    const Stone attacker = opposite(defender);
    VcfResult oppVcf = findWinningVcf(board, attacker, limits);
    analysis.nodes = oppVcf.nodes;
    analysis.timedOut = oppVcf.timedOut;

    if (!oppVcf.found) {
        return analysis;
    }

    analysis.opponentHasVcf = true;
    analysis.opponentPv = oppVcf.pv;

    // 1. All squares on opponent's winning VCF line (both attacker moves & defender replies).
    for (const Move m : oppVcf.pv) {
        appendUniqueLegal(board, renjuChecker_, defender, m, analysis.urgentDefenseMoves);
    }

    // 2. Final threat endpoints (e.g., both ends of the terminating open four).
    for (int i = 0; i < oppVcf.finalThreatCount && i < 2; ++i) {
        appendUniqueLegal(board, renjuChecker_, defender,
                          oppVcf.finalThreats[static_cast<std::size_t>(i)],
                          analysis.urgentDefenseMoves);
    }

    // 3. Defender's own legal counter-four moves (can preempt opponent's VCF with tempo).
    const std::vector<Move> counterFours = collectFourCreatingMoves(board, defender);
    for (const Move m : counterFours) {
        appendUniqueLegal(board, renjuChecker_, defender, m, analysis.urgentDefenseMoves);
    }

    return analysis;
}

OpponentVcfAnalysis VcfSearcher::analyzeOpponentVct(Board& board, Stone defender,
                                                    const std::vector<Move>& oppCandidates,
                                                    const VcfLimits& limits) {
    OpponentVcfAnalysis analysis{};
    if (defender == Stone::Empty || board.isFull() || board.moveCount() < 5) {
        return analysis;
    }

    const Stone attacker = opposite(defender);
    VcfResult vct = findWinningVctInPlace(board, attacker, oppCandidates, limits);
    analysis.nodes = vct.nodes;
    analysis.timedOut = vct.timedOut;

    if (!vct.found) {
        return analysis;
    }

    analysis.opponentHasVcf = true;
    analysis.opponentPv = vct.pv;

    // 1. All squares in opponent's VCT PV (open-3 move, sample defense, follow-up VCF squares).
    for (const Move m : vct.pv) {
        appendUniqueLegal(board, renjuChecker_, defender, m, analysis.urgentDefenseMoves);
    }

    // 2. All legal empty cells within +/-2 of vct.firstMove on the 4 axes through vct.firstMove.
    if (vct.firstMove.isValid()) {
        for (const auto& [dr, dc] : kDirections) {
            for (int off = -2; off <= 2; ++off) {
                if (off == 0) {
                    continue;
                }
                const int nr = vct.firstMove.r + off * dr;
                const int nc = vct.firstMove.c + off * dc;
                if (Board::isInBounds(nr, nc) && board.isEmpty(nr, nc)) {
                    appendUniqueLegal(board, renjuChecker_, defender, Move{nr, nc},
                                      analysis.urgentDefenseMoves);
                }
            }
        }
    }

    // 3. Defender's own legal counter-four moves (can preempt opponent's VCT with tempo).
    const std::vector<Move> counterFours = collectFourCreatingMoves(board, defender);
    for (const Move m : counterFours) {
        appendUniqueLegal(board, renjuChecker_, defender, m, analysis.urgentDefenseMoves);
    }

    return analysis;
}

namespace {

constexpr std::uint64_t kVctKeySalt = 0x9E3779B97F4A7C15ULL;
constexpr int kVctWidth = 18;

template <typename List>
void appendNearCells(const Board& board, Move center, List& out) {
    for (const auto& [dr, dc] : kDirections) {
        for (int off = -4; off <= 4; ++off) {
            if (off == 0) {
                continue;
            }
            const int nr = center.r + off * dr;
            const int nc = center.c + off * dc;
            if (Board::isInBounds(nr, nc) && board.isEmpty(nr, nc)) {
                out.add(Move{nr, nc});
            }
        }
    }
}

// Upper bound on true open-three axes through `m`: directions holding at least two other `side`
// stones within +-3 cells. Matches E4/E6 recursive-forbidden guard.
int rawThreeAxes(const Board& board, Move m, Stone side) noexcept {
    int axes = 0;
    for (const auto& [dr, dc] : kDirections) {
        int cnt = 0;
        for (int off = -3; off <= 3; ++off) {
            if (off == 0) {
                continue;
            }
            const int r = m.r + off * dr;
            const int c = m.c + off * dc;
            if (Board::isInBounds(r, c) && board.atUnchecked(r, c) == side) {
                ++cnt;
            }
        }
        if (cnt >= 2) {
            ++axes;
        }
    }
    return axes;
}

}  // namespace

bool VcfSearcher::runSubVcf(Board& board, Stone attacker, int maxPlies, std::uint64_t nodeCap,
                            std::vector<Move>* pv, bool& truncated) {
    if (timedOut_ || nodeLimitHit_) {
        truncated = true;
        return false;
    }
    const std::uint64_t savedMax = maxNodes_;
    const std::uint64_t subMax = nodes_ + nodeCap;
    if (savedMax == 0ULL || subMax < savedMax) {
        maxNodes_ = subMax;
    }

    bool found = false;
    bool subTruncated = false;
    const std::array<int, 3> stages = {4, 8, 12};
    int prev = 0;
    for (const int raw : stages) {
        const int stage = std::min(raw, maxPlies);
        if (stage <= prev) {
            continue;
        }
        prev = stage;
        std::array<Move, kMaxVcfPlies> pvBuf{};
        int pvLen = 0;
        std::array<Move, 2> finalThreats = {kInvalidMove, kInvalidMove};
        int finalThreatCount = 0;
        if (searchRecursive(board, attacker, 0, stage, kInvalidMove, pvBuf, pvLen, finalThreats,
                            finalThreatCount)) {
            found = true;
            if (pv != nullptr) {
                pv->assign(pvBuf.begin(), pvBuf.begin() + pvLen);
            }
            break;
        }
        if (timedOut_ || nodeLimitHit_) {
            subTruncated = true;
            break;
        }
    }

    maxNodes_ = savedMax;
    // A sub-search cap is not a global abort: only a real total-node exhaustion stays latched.
    if (nodeLimitHit_ && (savedMax == 0ULL || nodes_ < savedMax)) {
        nodeLimitHit_ = false;
    }
    if (!found && subTruncated) {
        truncated = true;
    }
    return found;
}

// Attacker to move. `last` is the defender's last stone (invalid at the root).
// Returns true only if the attacker has a proven forced win (see findWinningVctInPlace).
bool VcfSearcher::vctAttackNode(Board& board, Stone att, Move last, int depth, int level,
                                const CellList& carry, std::vector<Move>* pv, bool& truncated) {
    ++nodes_;
    if (checkAbort() || level >= kVctMaxLevel) {
        truncated = true;
        return false;
    }
    const Stone def = opposite(att);
    const bool attIsFbd = (att == renjuChecker_.ruleConfig().forbiddenStone);

    // The defender's last move may have created a four: the attacker must block it.
    if (last.isValid()) {
        std::array<Move, 2> g{};
        const int ng = fiveCellsAround(board, last, def, g);
        if (ng >= 2) {
            return false;
        }
        if (ng == 1) {
            const Move gm = g[0];
            const MoveThreatInfo gi = analyzeMoveThreats(board, gm, att, attIsFbd);
            if (gi.isImmediateWin) {
                if (pv != nullptr) {
                    pv->assign(1U, gm);
                }
                return true;
            }
            if (attIsFbd && renjuChecker_.isForbidden(board, gm, att)) {
                return false;
            }
            if (!board.makeMove(gm, att)) {
                return false;
            }
            bool childTrunc = false;
            const bool ok = vctDefendNode(board, att, gm, carry, depth, level + 1, pv, childTrunc);
            board.unmakeMove();
            if (ok) {
                if (pv != nullptr) {
                    pv->insert(pv->begin(), gm);
                }
                return true;
            }
            if (childTrunc) {
                truncated = true;
            }
            return false;
        }
    }

    const std::uint64_t key = board.hashForSide(att) ^ kVctKeySalt;
    if (probeFailCache(key, depth + 1)) {
        return false;
    }

    bool subTrunc = false;
    if (runSubVcf(board, att, vctSubPlies_, vctSubNodes_, pv, subTrunc)) {
        return true;
    }
    if (timedOut_ || nodeLimitHit_) {
        truncated = true;
        return false;
    }
    if (depth <= 0) {
        if (subTrunc) {
            truncated = true;
        } else {
            storeFailCache(key, 1);
        }
        return false;
    }

    VctMove* const buf = &vctBuf_[static_cast<std::size_t>(level) * kBoardCells];
    int n = 0;
    for (int r = 0; r < kBoardSize; ++r) {
        unsigned int mask =
            static_cast<unsigned int>(board.emptyRowMask(r) & board.dist2RowMask(r));
        while (mask != 0U) {
            const int c = std::countr_zero(mask);
            mask &= (mask - 1U);
            const Move m{r, c};
            const MoveThreatInfo info = analyzeMoveThreats(board, m, att, attIsFbd);
            if (info.isImmediateWin) {
                if (pv != nullptr) {
                    pv->assign(1U, m);
                }
                return true;
            }
            const bool four = info.threatCount > 0;
            if (four ? info.threatCount != 1 : info.openThreeCount == 0) {
                continue;  // (double fours / open fours are already decided by the sub-VCF)
            }
            if (attIsFbd && renjuChecker_.isForbidden(board, m, att)) {
                continue;
            }
            int prio = four ? 10000 + info.openThreeCount * 20000
                            : 30000 + (info.openThreeCount - 1) * 20000;
            if (last.isValid()) {
                const int dist = std::max(std::abs(m.r - last.r), std::abs(m.c - last.c));
                prio += std::max(0, 6 - dist) * 300;
            }
            prio += (7 - std::max(std::abs(m.r - 7), std::abs(m.c - 7))) * 10;
            if (level == 0 && vctHints_ != nullptr &&
                std::find(vctHints_->begin(), vctHints_->end(), m) != vctHints_->end()) {
                prio += 8000;
            }
            buf[n++] = VctMove{m, prio, four};
        }
    }
    std::sort(buf, buf + n, [](const VctMove& a, const VctMove& b) { return a.priority > b.priority; });

    const CellList none{};
    const int width = std::min(n, kVctWidth);
    bool anyTrunc = subTrunc;
    for (int i = 0; i < width; ++i) {
        const VctMove mv = buf[i];
        if (!board.makeMove(mv.move, att)) {
            continue;
        }
        std::vector<Move> childPv;
        bool branchTrunc = false;
        const bool ok = vctDefendNode(board, att, mv.move, none, mv.isFour ? depth : depth - 1,
                                      level + 1, pv != nullptr ? &childPv : nullptr, branchTrunc);
        board.unmakeMove();
        if (ok) {
            if (pv != nullptr) {
                pv->clear();
                pv->push_back(mv.move);
                pv->insert(pv->end(), childPv.begin(), childPv.end());
            }
            return true;
        }
        if (timedOut_ || nodeLimitHit_) {
            truncated = true;
            return false;
        }
        if (branchTrunc) {
            anyTrunc = true;
        }
    }
    if (anyTrunc) {
        truncated = true;
    } else {
        storeFailCache(key, depth + 1);
    }
    return false;
}

// Defender to move after the attacker's `last` stone. Returns true iff every defense loses.
bool VcfSearcher::vctDefendNode(Board& board, Stone att, Move last, const CellList& carry,
                                int depth, int level, std::vector<Move>* pv, bool& truncated) {
    ++nodes_;
    if (checkAbort() || level >= kVctMaxLevel) {
        truncated = true;
        return false;
    }
    const Stone def = opposite(att);
    const Stone fbdStone = renjuChecker_.ruleConfig().forbiddenStone;
    const bool attIsFbd = (att == fbdStone);
    const bool defIsFbd = (def == fbdStone);

    // 1. Attacker four(s) on board: the defender is forced.
    std::array<Move, 2> fv{};
    const int nf = fiveCellsAround(board, last, att, fv);
    if (nf >= 2) {
        if (pv != nullptr) {
            pv->clear();
        }
        return true;  // two distinct five cells, defender has no five of its own
    }
    if (nf == 1) {
        const Move f = fv[0];
        if (defIsFbd && renjuChecker_.isForbidden(board, f, def)) {
            if (pv != nullptr) {
                pv->clear();
            }
            return true;  // unique block is a forbidden point for the defender
        }
        if (!board.makeMove(f, def)) {
            return false;
        }
        bool ok = false;
        bool childTrunc = false;
        if (!winChecker_.checkWin(board, f, def)) {
            ok = vctAttackNode(board, att, f, depth, level + 1, carry, pv, childTrunc);
        }
        board.unmakeMove();
        if (ok) {
            if (pv != nullptr) {
                pv->insert(pv->begin(), f);
            }
            return true;
        }
        if (childTrunc) {
            truncated = true;
        }
        return false;
    }

    // 2. Free defense: the attacker must threaten an open four / double four (set `wins`).
    CellList cells = carry;
    appendNearCells(board, last, cells);
    if (cells.overflow) {
        truncated = true;
        return false;
    }
    CellList wins;
    for (int i = 0; i < cells.n; ++i) {
        const Move w = cells.v[static_cast<std::size_t>(i)];
        if (!board.isEmpty(w)) {
            continue;
        }
        const MoveThreatInfo wi = analyzeMoveThreats(board, w, att, attIsFbd);
        if ((wi.isImmediateWin || wi.threatCount >= 2) &&
            !(attIsFbd && renjuChecker_.isForbidden(board, w, att))) {
            wins.add(w);
        }
    }
    if (wins.n == 0) {
        return false;
    }

    // For a forbidden-stone attacker, a non-local defender move can only turn a winning point
    // into a forbidden 3-3 if that point has >= 2 geometric three axes (false-three rule).
    // Pick a safe anchor (<= 1 raw three axis); if none exists, abort this branch conservatively.
    Move anchor = kInvalidMove;
    if (!attIsFbd) {
        anchor = wins.v[0];
    } else {
        for (int i = 0; i < wins.n; ++i) {
            const Move w = wins.v[static_cast<std::size_t>(i)];
            if (rawThreeAxes(board, w, att) <= 1) {
                anchor = w;
                break;
            }
        }
        if (!anchor.isValid()) {
            truncated = true;
            return false;
        }
    }

    // Defender candidates = every counter-four (anywhere) + every cell that can touch the anchor
    // winning move's lines. Any other defender move loses at once to `anchor`.
    CellList defs;
    for (int r = 0; r < kBoardSize; ++r) {
        unsigned int mask =
            static_cast<unsigned int>(board.emptyRowMask(r) & board.dist2RowMask(r));
        while (mask != 0U) {
            const int c = std::countr_zero(mask);
            mask &= (mask - 1U);
            const Move m{r, c};
            const MoveThreatInfo ci = analyzeMoveThreats(board, m, def, defIsFbd);
            if (ci.isImmediateWin) {
                return false;  // defender already has a five available
            }
            if (ci.threatCount == 0) {
                continue;
            }
            if (defIsFbd && renjuChecker_.isForbidden(board, m, def)) {
                continue;
            }
            defs.add(m);
        }
    }
    const int counterFourCount = defs.n;
    appendNearCells(board, anchor, defs);
    defs.add(anchor);
    if (defs.overflow) {
        truncated = true;
        return false;
    }

    std::vector<Move> bestLine;
    for (int i = 0; i < defs.n; ++i) {
        const Move cmove = defs.v[static_cast<std::size_t>(i)];
        if (!board.isEmpty(cmove)) {
            continue;
        }
        if (i >= counterFourCount && defIsFbd && renjuChecker_.isForbidden(board, cmove, def)) {
            continue;  // illegal for the defender
        }
        if (!board.makeMove(cmove, def)) {
            continue;
        }
        if (winChecker_.checkWin(board, cmove, def)) {
            board.unmakeMove();
            return false;
        }
        std::array<Move, 2> tmp{};
        const bool counter = fiveCellsAround(board, cmove, def, tmp) > 0;

        bool ok = false;
        bool childTrunc = false;
        std::vector<Move> line;
        Move killer = kInvalidMove;
        if (!counter) {
            for (int k = 0; k < wins.n && !killer.isValid(); ++k) {
                const Move w = wins.v[static_cast<std::size_t>(k)];
                if (!board.isEmpty(w)) {
                    continue;
                }
                const MoveThreatInfo wi = analyzeMoveThreats(board, w, att, attIsFbd);
                if ((wi.isImmediateWin || wi.threatCount >= 2) &&
                    !(attIsFbd && renjuChecker_.isForbidden(board, w, att))) {
                    killer = w;
                }
            }
        }
        if (killer.isValid()) {
            ok = true;
            if (pv != nullptr) {
                line = {cmove, killer};
            }
        } else {
            std::vector<Move> child;
            ok = vctAttackNode(board, att, cmove, depth, level + 1, wins,
                               pv != nullptr ? &child : nullptr, childTrunc);
            if (ok && pv != nullptr) {
                line.push_back(cmove);
                line.insert(line.end(), child.begin(), child.end());
            }
        }
        board.unmakeMove();
        if (!ok) {
            if (childTrunc) {
                truncated = true;
            }
            return false;
        }
        if (pv != nullptr && line.size() > bestLine.size()) {
            bestLine = std::move(line);
        }
    }
    if (pv != nullptr) {
        if (bestLine.empty()) {
            bestLine.push_back(anchor);
        }
        *pv = std::move(bestLine);
    }
    return true;
}

VcfResult VcfSearcher::findWinningVctInPlace(Board& board, Stone attacker,
                                             const std::vector<Move>& candidates,
                                             const VcfLimits& limits) {
    if (limits.useDfpn && dfpnSearcher_ != nullptr) {
        return dfpnSearcher_->search(board, attacker, candidates, limits);
    }

    VcfResult res{};
    if (attacker == Stone::Empty || board.isFull() || board.moveCount() < 5) {
        return res;
    }
    if (limits.deadline != TimePoint{} && Clock::now() >= limits.deadline) {
        res.timedOut = true;
        return res;
    }

    Move oppImmWin = kInvalidMove;
    if (hasImmediateWin(board, opposite(attacker), oppImmWin)) {
        return res;
    }
    Move ownWin = kInvalidMove;
    if (hasImmediateWin(board, attacker, ownWin)) {
        res.found = true;
        res.firstMove = ownWin;
        res.pv = {ownWin};
        res.nodes = 1ULL;
        res.maxDepthReached = 1;
        return res;
    }

    deadline_ = limits.deadline;
    maxNodes_ = limits.maxNodes;
    nodes_ = 0ULL;
    maxDepthReached_ = 0;
    timedOut_ = false;
    nodeLimitHit_ = false;
    timeCheckMask_ = kVctTimeCheckMask;
    vctSubPlies_ = std::clamp(limits.maxPlies, 4, 12);
    vctHints_ = &candidates;

    std::vector<Move> pv;
    const int depth = std::clamp(limits.maxVctDepth, 0, kMaxVctDepth);
    bool rootTruncated = false;
    const bool found =
        vctAttackNode(board, attacker, kInvalidMove, depth, 0, CellList{}, &pv, rootTruncated);
    vctHints_ = nullptr;

    res.nodes = nodes_;
    res.timedOut = timedOut_;
    res.nodeLimitHit = nodeLimitHit_;
    if (found && !pv.empty() && pv[0].isValid() && board.isEmpty(pv[0])) {
        res.found = true;
        res.firstMove = pv[0];
        res.pv = std::move(pv);
        res.maxDepthReached = static_cast<int>(res.pv.size());
    }
    return res;
}

}  // namespace omok
