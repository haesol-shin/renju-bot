#include "omok/vcf_search.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace omok {

namespace {

constexpr std::uint64_t kVcfTimeCheckMask = 255ULL;  // Check steady_clock every 256 nodes.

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
      failCache_(kFailCacheSize) {}

void VcfSearcher::newTurn() noexcept {
    ++generation_;
    if (generation_ == 0U) {
        std::fill(failCache_.begin(), failCache_.end(), FailEntry{});
        generation_ = 1U;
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
    if (deadline_ != TimePoint{} && (nodes_ & kVcfTimeCheckMask) == 0ULL) {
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

    for (const auto& [dr, dc] : kDirections) {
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

bool VcfSearcher::createdImmediateWinThreat(const Board& board, Move lastMove,
                                            Stone stone) const noexcept {
    if (!lastMove.isValid() || stone == Stone::Empty) {
        return false;
    }
    const bool forbidOverline = (stone == renjuChecker_.ruleConfig().forbiddenStone);

    for (const auto& [dr, dc] : kDirections) {
        for (int offset = -4; offset <= 4; ++offset) {
            if (offset == 0) {
                continue;
            }
            const int pr = lastMove.r + offset * dr;
            const int pc = lastMove.c + offset * dc;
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

            if (forbidOverline) {
                if (count == 5) {
                    return true;
                }
            } else {
                if (count >= 5) {
                    return true;
                }
            }
        }
    }

    return false;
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

int VcfSearcher::generateFourCandidates(
    const Board& board, Stone attacker, Move lastAttackerMove,
    std::array<VcfCandidate, kMaxFourCands>& outCands) const noexcept {
    const bool forbidOverline = (attacker == renjuChecker_.ruleConfig().forbiddenStone);
    int count = 0;

    for (int r = 0; r < kBoardSize; ++r) {
        unsigned int mask =
            static_cast<unsigned int>(board.emptyRowMask(r) & board.dist2RowMask(r));
        while (mask != 0U) {
            const int c = std::countr_zero(mask);
            mask &= (mask - 1U);
            const Move m{r, c};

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

            if (count >= static_cast<int>(kMaxFourCands)) {
                return count;
            }
            outCands[static_cast<std::size_t>(count++)] = VcfCandidate{m, info, priority};
        }
    }

    return count;
}

std::vector<Move> VcfSearcher::collectFourCreatingMoves(const Board& board, Stone side) const {
    std::vector<Move> moves;
    if (side == Stone::Empty || board.moveCount() < 3) {
        return moves;
    }

    std::array<VcfCandidate, kMaxFourCands> cands{};
    const int count = generateFourCandidates(board, side, kInvalidMove, cands);
    moves.reserve(static_cast<std::size_t>(count));

    for (int i = 0; i < count; ++i) {
        const VcfCandidate& cand = cands[static_cast<std::size_t>(i)];
        if (cand.info.isImmediateWin || !renjuChecker_.isForbidden(board, cand.move, side)) {
            moves.push_back(cand.move);
        }
    }
    return moves;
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

    auto& cands = candBuf_[static_cast<std::size_t>(ply)];
    const int candCount = generateFourCandidates(board, attacker, lastAttackerMove, cands);
    if (candCount == 0) {
        storeFailCache(hashKey, remaining);
        return false;
    }

    std::sort(cands.begin(), cands.begin() + candCount,
              [](const VcfCandidate& a, const VcfCandidate& b) { return a.priority > b.priority; });

    const Stone defender = opposite(attacker);
    const bool attackerIsForbiddenColor =
        (attacker == renjuChecker_.ruleConfig().forbiddenStone);
    const bool defenderIsForbiddenColor =
        (defender == renjuChecker_.ruleConfig().forbiddenStone);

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
        const Move def = cand.info.threats[0];
        if (!def.isValid() || !board.isEmpty(def)) {
            continue;
        }

        if (!board.makeMove(cand.move, attacker)) {
            continue;
        }

        // 4a. White forbidden-point trap: unique defense cell `def` is forbidden for Black!
        // Note: RenjuRuleChecker::isForbidden checks exact-5 priority first, so `true`
        // guarantees Black cannot win on `def` AND cannot legally block it.
        if (defenderIsForbiddenColor && renjuChecker_.isForbidden(board, def, defender)) {
            board.unmakeMove();
            outPv[static_cast<std::size_t>(ply)] = cand.move;
            outPvLen = ply + 1;
            outFinalThreats = {def, kInvalidMove};
            outFinalThreatCount = 1;
            return true;
        }

        // If no further attacker ply remains after defender's forced block, this branch cannot win.
        if (ply + 2 >= maxPlies || ply + 2 >= kMaxVcfPlies) {
            board.unmakeMove();
            continue;
        }

        if (!board.makeMove(def, defender)) {
            board.unmakeMove();
            continue;
        }

        // 4b. If defender's forced block wins immediately OR creates a counter-four,
        // attacker has no immediate 5-win left (def occupied the sole threat) so branch fails!
        if (winChecker_.checkWin(board, def, defender) ||
            createdImmediateWinThreat(board, def, defender)) {
            board.unmakeMove();
            board.unmakeMove();
            continue;
        }

        if (searchRecursive(board, attacker, ply + 2, maxPlies, cand.move, outPv, outPvLen,
                            outFinalThreats, outFinalThreatCount)) {
            board.unmakeMove();
            board.unmakeMove();
            outPv[static_cast<std::size_t>(ply)] = cand.move;
            outPv[static_cast<std::size_t>(ply + 1)] = def;
            return true;
        }

        board.unmakeMove();
        board.unmakeMove();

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

VcfResult VcfSearcher::findWinningVctInPlace(Board& board, Stone attacker,
                                             const std::vector<Move>& candidates,
                                             const VcfLimits& limits) {
    VcfResult res{};
    if (attacker == Stone::Empty || board.isFull() || board.moveCount() < 5) {
        return res;
    }
    if (limits.deadline != TimePoint{} && Clock::now() >= limits.deadline) {
        res.timedOut = true;
        return res;
    }

    const Stone opp = opposite(attacker);
    Move oppImmWin = kInvalidMove;
    if (hasImmediateWin(board, opp, oppImmWin)) {
        return res;
    }

    const bool ownForbidOverline = (attacker == renjuChecker_.ruleConfig().forbiddenStone);
    const bool oppForbidOverline = (opp == renjuChecker_.ruleConfig().forbiddenStone);

    std::uint64_t totalNodes = 0ULL;
    int checkedOpenThrees = 0;
    constexpr int kMaxOpenThreeCands = 10;

    for (const Move m : candidates) {
        if (checkedOpenThrees >= kMaxOpenThreeCands) {
            break;
        }
        if (limits.deadline != TimePoint{} && Clock::now() >= limits.deadline) {
            res.timedOut = true;
            break;
        }
        if (limits.maxNodes > 0ULL && totalNodes >= limits.maxNodes) {
            res.nodeLimitHit = true;
            break;
        }
        if (!m.isValid() || !board.isEmpty(m)) {
            continue;
        }

        const MoveThreatInfo info = analyzeMoveThreats(board, m, attacker, ownForbidOverline);
        if (info.openThreeCount <= 0 || info.isImmediateWin || info.threatCount > 0) {
            continue;
        }
        if (renjuChecker_.isForbidden(board, m, attacker)) {
            continue;
        }

        ++checkedOpenThrees;
        if (!board.makeMove(m, attacker)) {
            continue;
        }

        // Verify `m` actually creates a real legal open-4 threat on at least one axis,
        // and collect all empty cells within ±4 on every such threatening axis.
        std::vector<Move> axisBlocks;
        axisBlocks.reserve(10);
        bool hasRealOpenFourThreat = false;

        for (const auto& [dr, dc] : kDirections) {
            bool axisHasOpenFour = false;
            for (int off = -3; off <= 3; ++off) {
                if (off == 0) {
                    continue;
                }
                const int nr = m.r + off * dr;
                const int nc = m.c + off * dc;
                if (!Board::isInBounds(nr, nc) || !board.isEmpty(nr, nc)) {
                    continue;
                }
                const Move ext{nr, nc};
                const MoveThreatInfo extInfo =
                    analyzeMoveThreats(board, ext, attacker, ownForbidOverline);
                if (!extInfo.isImmediateWin && extInfo.threatCount >= 2 &&
                    !renjuChecker_.isForbidden(board, ext, attacker)) {
                    axisHasOpenFour = true;
                    break;
                }
            }
            if (axisHasOpenFour) {
                hasRealOpenFourThreat = true;
                for (int off = -4; off <= 4; ++off) {
                    if (off == 0) {
                        continue;
                    }
                    const int nr = m.r + off * dr;
                    const int nc = m.c + off * dc;
                    if (Board::isInBounds(nr, nc) && board.isEmpty(nr, nc)) {
                        appendUniqueLegal(board, renjuChecker_, opp, Move{nr, nc}, axisBlocks);
                    }
                }
            }
        }

        if (!hasRealOpenFourThreat || axisBlocks.empty()) {
            board.unmakeMove();
            continue;
        }

        // Collect opponent's legal counter-four moves (can preempt with tempo).
        const std::vector<Move> oppCounterFours = collectFourCreatingMoves(board, opp);
        if (oppCounterFours.size() > 2U) {
            // Too many counter-fours: let full Alpha-Beta evaluate instead of VCT proof.
            board.unmakeMove();
            continue;
        }

        bool allDefensesRefuted = true;
        Move sampleDef = kInvalidMove;
        std::vector<Move> sampleVcfPv;

        // 1. Check all opponent counter-four refutations first (cheapest to disprove!).
        for (const Move cf : oppCounterFours) {
            if (limits.deadline != TimePoint{} && Clock::now() >= limits.deadline) {
                res.timedOut = true;
                allDefensesRefuted = false;
                break;
            }
            if (limits.maxNodes > 0ULL && totalNodes >= limits.maxNodes) {
                res.nodeLimitHit = true;
                allDefensesRefuted = false;
                break;
            }
            const MoveThreatInfo cfInfo = analyzeMoveThreats(board, cf, opp, oppForbidOverline);
            if (cfInfo.isImmediateWin || cfInfo.threatCount >= 2) {
                allDefensesRefuted = false;
                break;
            }
            if (!board.makeMove(cf, opp)) {
                allDefensesRefuted = false;
                break;
            }
            const Move forcedReply = cfInfo.threats[0];
            if (!forcedReply.isValid() || !board.isEmpty(forcedReply) ||
                renjuChecker_.isForbidden(board, forcedReply, attacker)) {
                board.unmakeMove();
                allDefensesRefuted = false;
                break;
            }
            // Threat analysis of the attacker's forced reply (evaluated BEFORE it is placed).
            const MoveThreatInfo repInfo =
                analyzeMoveThreats(board, forcedReply, attacker, ownForbidOverline);
            if (!board.makeMove(forcedReply, attacker)) {
                board.unmakeMove();
                allDefensesRefuted = false;
                break;
            }
            // Turn bookkeeping: after cf (opp) + forcedReply (attacker) it is the OPPONENT's move.
            // The attacker must never be granted two consecutive moves here.
            bool won = winChecker_.checkWin(board, forcedReply, attacker);
            if (!won) {
                Move oppWin2 = kInvalidMove;
                if (hasImmediateWin(board, opp, oppWin2)) {
                    won = false;
                } else if (repInfo.isImmediateWin) {
                    won = true;
                } else if (repInfo.threatCount >= 2) {
                    // Open four / double four with no opponent immediate win: unstoppable.
                    won = true;
                } else if (repInfo.threatCount == 1) {
                    const Move oppReply2 = repInfo.threats[0];
                    if (!oppReply2.isValid() || !board.isEmpty(oppReply2)) {
                        won = false;
                    } else if (renjuChecker_.isForbidden(board, oppReply2, opp)) {
                        // Forbidden-point trap: the opponent cannot legally block.
                        won = true;
                    } else if (!board.makeMove(oppReply2, opp)) {
                        won = false;
                    } else {
                        // Opponent was forced to block; only now is it the attacker's turn.
                        Move attWin = kInvalidMove;
                        Move oppWin3 = kInvalidMove;
                        if (hasImmediateWin(board, attacker, attWin)) {
                            won = true;
                        } else if (hasImmediateWin(board, opp, oppWin3)) {
                            won = false;  // conservative: the block created an opponent four
                        } else {
                            VcfLimits sub{};
                            sub.maxPlies = std::min(limits.maxPlies, 10);
                            sub.deadline = limits.deadline;
                            sub.maxNodes =
                                (limits.maxNodes > 0ULL)
                                    ? std::min<std::uint64_t>(2500ULL, limits.maxNodes - totalNodes)
                                    : 2500ULL;
                            const VcfResult subRes = findWinningVcfInPlace(board, attacker, sub);
                            totalNodes += subRes.nodes;
                            won = subRes.found;
                        }
                        board.unmakeMove();  // oppReply2
                    }
                } else {
                    // Opponent has a free move: be conservative and delegate to Alpha-Beta.
                    won = false;
                }
            }
            board.unmakeMove();  // forcedReply
            board.unmakeMove();  // cf
            if (!won) {
                allDefensesRefuted = false;
                break;
            }
        }

        // 2. Check every legal blocking square on the threatening axis(es).
        if (allDefensesRefuted) {
            for (const Move def : axisBlocks) {
                if (limits.deadline != TimePoint{} && Clock::now() >= limits.deadline) {
                    res.timedOut = true;
                    allDefensesRefuted = false;
                    break;
                }
                if (limits.maxNodes > 0ULL && totalNodes >= limits.maxNodes) {
                    res.nodeLimitHit = true;
                    allDefensesRefuted = false;
                    break;
                }
                if (!board.makeMove(def, opp)) {
                    allDefensesRefuted = false;
                    break;
                }
                if (winChecker_.checkWin(board, def, opp)) {
                    board.unmakeMove();
                    allDefensesRefuted = false;
                    break;
                }
                VcfLimits sub{};
                sub.maxPlies = std::min(limits.maxPlies, 10);
                sub.deadline = limits.deadline;
                sub.maxNodes =
                    (limits.maxNodes > 0ULL)
                        ? std::min<std::uint64_t>(2500ULL, limits.maxNodes - totalNodes)
                        : 2500ULL;
                const VcfResult subRes = findWinningVcfInPlace(board, attacker, sub);
                totalNodes += subRes.nodes;
                board.unmakeMove();

                if (!subRes.found) {
                    allDefensesRefuted = false;
                    break;
                }
                if (!sampleDef.isValid()) {
                    sampleDef = def;
                    sampleVcfPv = subRes.pv;
                }
            }
        }

        board.unmakeMove();  // undo m

        if (allDefensesRefuted) {
            res.found = true;
            res.firstMove = m;
            res.pv.clear();
            res.pv.push_back(m);
            if (sampleDef.isValid()) {
                res.pv.push_back(sampleDef);
            }
            for (const Move pm : sampleVcfPv) {
                res.pv.push_back(pm);
            }
            res.nodes = totalNodes;
            res.maxDepthReached = static_cast<int>(res.pv.size());
            return res;
        }
    }

    res.nodes = totalNodes;
    return res;
}

}  // namespace omok
