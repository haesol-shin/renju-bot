#include "omok/vcf_strategy.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace omok {

static constexpr bool kEnableQSearch = true;
static constexpr bool kEnableCountermoveAndMalus = true;
static constexpr bool kEnableDynamicTime = true;
static constexpr bool kEnableDefenseVct = true;
static constexpr bool kEnableSafeRfp = true;
static constexpr bool kEnableNullMove = false;
static constexpr bool kEnableThreatAwarePruning = true;
static constexpr bool kEnableDeferredTtMove = true;
static constexpr bool kEnableLeafVcf = false;

namespace {

constexpr int kInfScore = 10000000;
constexpr int kMateScore = TranspositionTable::kMateScore;
constexpr int kMateThreshold = TranspositionTable::kMateThreshold;
constexpr std::uint64_t kTimeCheckInterval = 512ULL;  // Check steady_clock every 512 nodes.
constexpr int kHistoryMax = 16384;
constexpr int kFourThreatThreshold = 3200;
constexpr int kOpenThreeThreshold = 2200;
constexpr int kOpenFourCheckScore = 16200;
constexpr int kQSearchOpenFourThreshold = 16000;
constexpr int kQSearchMaxDepth = 4;
constexpr int kRfpMarginPerDepth = 1800;
constexpr int kPvVcfTriggerEval = 3500;
constexpr int kPvVcfMaxPlies = 12;
constexpr std::uint64_t kPvVcfMaxNodes = 300ULL;

constexpr std::size_t colorIndex(Stone s) noexcept {
    return (s == Stone::Black) ? 0U : 1U;
}

constexpr std::size_t cellIndex(Move m) noexcept {
    return static_cast<std::size_t>(m.r * kBoardSize + m.c);
}

int computeElapsedMs(TimePoint startPoint) noexcept {
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - startPoint).count();
    return elapsed > 0 ? static_cast<int>(elapsed) : 0;
}

std::uint64_t computeSafeNps(std::uint64_t nodes, int timeMs) noexcept {
    if (timeMs <= 0) {
        return nodes;
    }
    return (nodes * 1000ULL) / static_cast<std::uint64_t>(timeMs);
}

}  // namespace

VcfSearchStrategy::VcfSearchStrategy(const WinChecker& winChecker,
                                     const RenjuRuleChecker& renjuChecker,
                                     std::unique_ptr<ISearchEvaluator> evaluator,
                                     std::size_t ttSizeMb, int maxDepth)
    : winChecker_(winChecker),
      renjuChecker_(renjuChecker),
      moveGenerator_(winChecker, renjuChecker),
      vcfSearcher_(winChecker, renjuChecker),
      evaluator_(std::move(evaluator)),
      tt_(ttSizeMb),
      maxDepth_(std::clamp(maxDepth, 1, kMaxIterDepth)) {
    for (auto& arr : history_) {
        arr.fill(0);
    }
    for (auto& arr : countermoves_) {
        arr.fill(kInvalidMove);
    }
    for (auto& k : killers_) {
        k[0] = kInvalidMove;
        k[1] = kInvalidMove;
    }
}

bool VcfSearchStrategy::checkTimeout() noexcept {
    if (timeUp_) {
        return true;
    }
    if (maxNodes_ > 0ULL && nodes_ >= maxNodes_) {
        timeUp_ = true;
        return true;
    }
    if (nodes_ >= nextTimeCheck_) {
        nextTimeCheck_ = nodes_ + kTimeCheckInterval;
        if (Clock::now() >= hardDeadline_) {
            timeUp_ = true;
            return true;
        }
    }
    return false;
}

bool VcfSearchStrategy::isLegalMove(const Board& board, Move m, Stone sideToMove) const noexcept {
    return m.isValid() && board.isEmpty(m) && !renjuChecker_.isForbidden(board, m, sideToMove);
}

void VcfSearchStrategy::recordKiller(int ply, Move m) noexcept {
    if (ply < 0 || ply >= kMaxPly || !m.isValid()) {
        return;
    }
    auto& slot = killers_[static_cast<std::size_t>(ply)];
    if (slot[0] != m) {
        slot[1] = slot[0];
        slot[0] = m;
    }
}

void VcfSearchStrategy::recordHistory(Stone sideToMove, Move m, int depth) noexcept {
    if (sideToMove == Stone::Empty || !m.isValid()) {
        return;
    }
    int& h = history_[colorIndex(sideToMove)][cellIndex(m)];
    const int bonus = std::min(depth * depth * 32, 2048);
    h += bonus - (h * bonus) / kHistoryMax;
}

void VcfSearchStrategy::penalizeHistory(Stone sideToMove, Move m, int depth) noexcept {
    if (sideToMove == Stone::Empty || !m.isValid()) {
        return;
    }
    int& h = history_[colorIndex(sideToMove)][cellIndex(m)];
    const int malus = std::min(depth * depth * 16, 1024);
    h += -malus - (h * malus) / kHistoryMax;
}

void VcfSearchStrategy::ageHistory() noexcept {
    for (auto& sideHist : history_) {
        for (int& h : sideHist) {
            h /= 2;
        }
    }
}

Move VcfSearchStrategy::chooseOpeningMove(const Board& board, Stone sideToMove) const noexcept {
    return openingBook_.choose(board, sideToMove, renjuChecker_);
}

bool VcfSearchStrategy::leafVcf(Board& board, Stone sideToMove, int ply, int& outScore) {
    // O(1) gate. A zero count guarantees the pattern is absent (counts may only over-estimate):
    // no four/five on board (qsearch / ForcedDefense own those nodes) and enough own three
    // material for a VCF to start. An own open three alone is already resolved by qsearch
    // (open four), so the gate is "open three or two closed threes".
    const TacticalSummary ts = evaluator_->tacticalSummary(sideToMove);
    if (ts.ownFive != 0 || ts.oppFive != 0 || ts.ownFour != 0 || ts.oppFour != 0 ||
        (ts.ownOpenThree == 0 && ts.ownClosedThree < 2)) {
        return false;
    }

    VcfLimits limits{};
    limits.maxPlies = kLeafVcfMaxPlies;
    limits.deadline = hardDeadline_;
    limits.maxNodes = kLeafVcfMaxNodes;

    const VcfResult res = vcfSearcher_.findWinningVcfInPlace(board, sideToMove, limits);
    nodes_ += res.nodes;
    if (res.timedOut) {
        timeUp_ = true;
        return false;
    }
    if (!res.found || res.pv.empty()) {
        return false;
    }

    const int extraPlies = (res.finalThreatCount > 0) ? 2 : 0;
    outScore = kMateScore - (ply + static_cast<int>(res.pv.size()) + extraPlies);
    const std::size_t p = static_cast<std::size_t>(ply);
    pvTable_[p][0] = res.firstMove;
    pvLength_[p] = 1;
    return true;
}

int VcfSearchStrategy::qsearch(Board& board, Stone sideToMove, int alpha, int beta, int ply,
                               int qDepth) {
    ++nodes_;
    if (checkTimeout()) {
        return 0;
    }

    if (board.isFull()) {
        return 0;
    }

    if (qDepth >= kQSearchMaxDepth || ply >= kMaxPly - 1) {
        return evaluator_->evaluateCurrent(sideToMove);
    }

    const std::size_t p = static_cast<std::size_t>(ply);

    // O(1) gating (EXP-009a): with no five/four on board for either side, status is Normal,
    // so stand-pat can be resolved before any candidate generation. Moves with
    // score >= kQSearchOpenFourThreshold need an own open three (open four) or two own
    // threes (double four), or an opponent open three to defend; without those, qsearch
    // can only return stand-pat.
    {
        const TacticalSummary ts = evaluator_->tacticalSummary(sideToMove);
        if (ts.ownFive == 0 && ts.oppFive == 0 && ts.ownFour == 0 && ts.oppFour == 0) {
            const int pat = evaluator_->evaluateCurrent(sideToMove);
            if (pat >= beta) {
                return pat;
            }
            if (pat > alpha) {
                alpha = pat;
            }
            if (qDepth >= 2) {
                return alpha;
            }
            if (ts.ownOpenThree == 0 && ts.oppOpenThree == 0 && ts.ownClosedThree < 2) {
                return alpha;
            }
        }
    }

    auto& moves = moveBuf_[p];
    int count = 0;
    const bool lazyForbidden = (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
    const TacticalStatus status =
        moveGenerator_.generateForSearch(board, sideToMove, moves, count, lazyForbidden);

    if (status == TacticalStatus::ImmediateWin) {
        return kMateScore - (ply + 1);
    }
    if (status == TacticalStatus::OpponentUnstoppable) {
        return -(kMateScore - (ply + 2));
    }
    if (count == 0) {
        return 0;
    }

    const Stone opp = opposite(sideToMove);

    if (status == TacticalStatus::ForcedDefense) {
        const Move m = moves[0].move;
        if (!board.makeMove(m, sideToMove)) {
            return evaluator_->evaluateCurrent(sideToMove);
        }
        evaluator_->onMakeMove(board, m, sideToMove);

        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
        } else {
            score = -qsearch(board, opp, -beta, -alpha, ply + 1, qDepth + 1);
        }

        board.unmakeMove();
        evaluator_->onUnmakeMove(board, m, sideToMove);
        if (timeUp_) {
            return 0;
        }
        return score;
    }

    // TacticalStatus::Normal: stand-pat evaluation.
    const int pat = evaluator_->evaluateCurrent(sideToMove);
    if (pat >= beta) {
        return pat;
    }
    if (pat > alpha) {
        alpha = pat;
    }

    if (qDepth >= 2) {
        return alpha;
    }

    // Search only strong open-4 / double-4 tactical threats (score >= 16000), up to 4 moves.
    std::array<ScoredMove, 16> tacMoves{};
    int tacCount = 0;
    for (int i = 0; i < count; ++i) {
        const ScoredMove sm = moves[static_cast<std::size_t>(i)];
        if (sm.score >= kQSearchOpenFourThreshold) {
            if (tacCount < 16) {
                tacMoves[static_cast<std::size_t>(tacCount++)] = sm;
            }
        }
    }

    int tried = 0;
    for (int i = 0; i < tacCount && tried < 4; ++i) {
        int bestIdx = i;
        for (int j = i + 1; j < tacCount; ++j) {
            if (tacMoves[static_cast<std::size_t>(j)].score >
                tacMoves[static_cast<std::size_t>(bestIdx)].score) {
                bestIdx = j;
            }
        }
        if (bestIdx != i) {
            std::swap(tacMoves[static_cast<std::size_t>(i)],
                      tacMoves[static_cast<std::size_t>(bestIdx)]);
        }

        const Move m = tacMoves[static_cast<std::size_t>(i)].move;
        if (lazyForbidden && renjuChecker_.isForbidden(board, m, sideToMove)) {
            continue;
        }

        if (!board.makeMove(m, sideToMove)) {
            continue;
        }
        evaluator_->onMakeMove(board, m, sideToMove);

        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
        } else {
            score = -qsearch(board, opp, -beta, -alpha, ply + 1, qDepth + 1);
        }

        board.unmakeMove();
        evaluator_->onUnmakeMove(board, m, sideToMove);

        if (timeUp_) {
            return 0;
        }

        ++tried;
        if (score >= beta) {
            return score;
        }
        if (score > alpha) {
            alpha = score;
        }
    }

    return alpha;
}

int VcfSearchStrategy::negamax(Board& board, Stone sideToMove, int depth, int alpha, int beta,
                               int ply, int extensions, bool allowNull) {
    const std::size_t p = static_cast<std::size_t>(ply);
    pvLength_[p] = 0;

    ++nodes_;
    if (checkTimeout()) {
        return 0;
    }

    if (board.isFull()) {
        return 0;
    }

    // Mate-distance pruning.
    const int mateUpper = kMateScore - (ply + 1);
    const int mateLower = -(kMateScore - (ply + 2));
    if (alpha >= mateUpper) {
        return alpha;
    }
    if (beta <= mateLower) {
        return beta;
    }

    if (depth <= 0 || ply >= kMaxPly - 1) {
        if constexpr (kEnableQSearch) {
            if (depth <= 0 && ply < kMaxPly - 2) {
                const int qScore = qsearch(board, sideToMove, alpha, beta, ply, 0);
                if constexpr (kEnableLeafVcf) {
                    // Leaf VCF (EXP-011): only when qsearch neither cut off nor already found a
                    // mate; runs for either side to move so "my move, then opponent VCF" is seen.
                    int vcfScore = 0;
                    if (!timeUp_ && enableVcf_ && qScore < beta && qScore < kMateThreshold &&
                        leafVcf(board, sideToMove, ply, vcfScore)) {
                        return vcfScore;
                    }
                    if (timeUp_) {
                        return 0;
                    }
                }
                return qScore;
            }
        }
        return evaluator_->evaluateCurrent(sideToMove);
    }

    const bool isPvNode = (beta - alpha > 1);
    const std::uint64_t hashKey = board.hashForSide(sideToMove);

    int ttScore = 0;
    Move ttMove = kInvalidMove;
    if (tt_.probe(hashKey, depth, alpha, beta, ply, ttScore, ttMove)) {
        if (!isPvNode) {
            return ttScore;
        }
    }

    // TT Move Legality Guard: never trust an unverified TT move.
    if (ttMove.isValid() && !isLegalMove(board, ttMove, sideToMove)) {
        ttMove = kInvalidMove;
    }

    // O(1) tactical snapshot (EXP-009b).
    const TacticalSummary ts = evaluator_->tacticalSummary(sideToMove);
    const bool noFiveFour =
        (ts.ownFive == 0 && ts.oppFive == 0 && ts.ownFour == 0 && ts.oppFour == 0);

    // Safe Reverse Futility Pruning: only when NO four/five and NO open three exists for
    // either side (false open threes of Black are over-valued by the static eval).
    if (kEnableSafeRfp && !isPvNode && depth <= 3 && std::abs(beta) < kMateThreshold &&
        noFiveFour && ts.oppOpenThree == 0 && ts.ownOpenThree == 0) {
        const int staticEval = evaluator_->evaluateCurrent(sideToMove);
        if (staticEval - depth * kRfpMarginPerDepth >= beta) {
            return beta;
        }
    }

    // Safe Null-Move Pruning (EXP-010): only in non-PV quiet nodes (no 5/4/open-3 for either side)
    // and away from full-board zugzwang; never two null moves in a row.
    if (kEnableNullMove && allowNull && !isPvNode && depth >= 3 && ply >= 1 &&
        std::abs(beta) < kMateThreshold && noFiveFour && ts.oppOpenThree == 0 &&
        ts.ownOpenThree == 0 && board.moveCount() < 180) {
        const int staticEval = evaluator_->evaluateCurrent(sideToMove);
        if (staticEval >= beta) {
            const int r = (depth >= 6) ? 3 : 2;
            const int nullDepth = std::max(0, depth - 1 - r);
            const int nullScore = -negamax(board, opposite(sideToMove), nullDepth, -beta, -beta + 1,
                                           ply + 1, extensions, false);
            if (timeUp_) {
                return 0;
            }
            if (nullScore >= beta && nullScore < kMateThreshold) {
                return beta;
            }
        }
    }

    // Threat-aware pruning applies when the opponent has an open three and nobody has a four.
    const bool threatAware = kEnableThreatAwarePruning && !isPvNode && noFiveFour &&
                             ts.oppOpenThree > 0;

    const Stone opp = opposite(sideToMove);
    const bool oppIsForbiddenColor = (opp == renjuChecker_.ruleConfig().forbiddenStone);
    const bool lazyForbidden = (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
    const std::size_t cIdx = colorIndex(sideToMove);
    const Move k0 = killers_[p][0];
    const Move k1 = killers_[p][1];
    const Move prevMove =
        (board.moveCount() > 0) ? board.history().back().move : kInvalidMove;
    const Move cm = (kEnableCountermoveAndMalus && prevMove.isValid())
                        ? countermoves_[cIdx][cellIndex(prevMove)]
                        : kInvalidMove;

    const int origAlpha = alpha;
    int bestScore = -kInfScore;
    Move bestMove = kInvalidMove;
    int legalTried = 0;
    std::array<Move, 32> quietTried{};
    int quietCount = 0;

    // 100% sound instant-win proof for a move `m` (valid only when the opponent has NO four,
    // i.e. status == Normal): a legal open four / White double four, or a White forbidden-point
    // trap, wins in 3 plies without expanding any child node.
    auto provesInstantWin = [&](Move m, int hScore, int tried) -> bool {
        if (!(hScore >= kOpenFourCheckScore ||
              (oppIsForbiddenColor && hScore >= 3800 && tried < 2))) {
            return false;
        }
        const MoveThreatInfo threatInfo =
            VcfSearcher::analyzeMoveThreats(board, m, sideToMove, lazyForbidden);
        bool provenUnstoppable = (!threatInfo.isImmediateWin && threatInfo.threatCount >= 2);
        if (!provenUnstoppable && !threatInfo.isImmediateWin && oppIsForbiddenColor &&
            threatInfo.threatCount == 1) {
            if (board.makeMove(m, sideToMove)) {
                provenUnstoppable = renjuChecker_.isForbidden(board, threatInfo.threats[0], opp);
                board.unmakeMove();
            }
        }
        return provenUnstoppable;
    };

    // Deferred move generation (EXP-009c): with no five/four on the board for either side the
    // node status is guaranteed Normal, so the (legality-verified) TT move can be searched
    // BEFORE generateForSearch(); a cutoff skips candidate generation and ordering entirely.
    bool ttDeferredDone = false;
    if (kEnableDeferredTtMove && ttMove.isValid() && noFiveFour && !(isPvNode && ply == 2)) {
        const int ttH = moveGenerator_.heuristicMoveScore(board, ttMove, sideToMove);
        const bool ttOpenThree = (ttH >= kOpenThreeThreshold);

        if (provesInstantWin(ttMove, ttH, 0)) {
            const int winScore = kMateScore - (ply + 3);
            pvTable_[p][0] = ttMove;
            pvLength_[p] = 1;
            tt_.store(hashKey, winScore, std::max(depth, 1), TTBound::Exact, ttMove, ply);
            return winScore;
        }

        if (board.makeMove(ttMove, sideToMove)) {
            evaluator_->onMakeMove(board, ttMove, sideToMove);

            int score = 0;
            if (winChecker_.checkWin(board, ttMove, sideToMove)) {
                score = kMateScore - (ply + 1);
                pvLength_[p + 1U] = 0;
            } else {
                score = -negamax(board, opp, depth - 1, -beta, -alpha, ply + 1, extensions);
            }

            board.unmakeMove();
            evaluator_->onUnmakeMove(board, ttMove, sideToMove);

            if (timeUp_) {
                return 0;
            }

            ttDeferredDone = true;
            legalTried = 1;
            bestScore = score;
            bestMove = ttMove;

            if (score > alpha) {
                alpha = score;
                pvTable_[p][0] = ttMove;
                const int childLen = pvLength_[p + 1U];
                for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                    pvTable_[p][static_cast<std::size_t>(k + 1)] =
                        pvTable_[p + 1U][static_cast<std::size_t>(k)];
                }
                pvLength_[p] = std::min(childLen + 1, kMaxPly);

                if (alpha >= beta) {
                    if (!ttOpenThree) {
                        recordKiller(ply, ttMove);
                        recordHistory(sideToMove, ttMove, depth);
                        if constexpr (kEnableCountermoveAndMalus) {
                            if (prevMove.isValid()) {
                                countermoves_[cIdx][cellIndex(prevMove)] = ttMove;
                            }
                        }
                    }
                    tt_.store(hashKey, bestScore, depth, TTBound::Lower, bestMove, ply);
                    return bestScore;
                }
            }

            if constexpr (kEnableCountermoveAndMalus) {
                if (!ttOpenThree) {
                    quietTried[static_cast<std::size_t>(quietCount++)] = ttMove;
                }
            }
        }
    }

    auto& moves = moveBuf_[p];
    int count = 0;
    const TacticalStatus status =
        moveGenerator_.generateForSearch(board, sideToMove, moves, count, lazyForbidden);

    if (status == TacticalStatus::ImmediateWin) {
        const Move winMove = moves[0].move;
        pvTable_[p][0] = winMove;
        pvLength_[p] = 1;
        const int winScore = kMateScore - (ply + 1);
        tt_.store(hashKey, winScore, std::max(depth, 1), TTBound::Exact, winMove, ply);
        return winScore;
    }

    if (status == TacticalStatus::OpponentUnstoppable) {
        const int loseScore = -(kMateScore - (ply + 2));
        tt_.store(hashKey, loseScore, std::max(depth, 1), TTBound::Exact, kInvalidMove, ply);
        return loseScore;
    }

    if (count == 0) {
        return 0;
    }

    // Ultra-lightweight PV-only Pre-VCF probe at ply == 2 (our 2nd move after opp reply).
    // Proves 1-move VCT setups leading into a forced VCF with negligible CPU cost.
    if (enableVcf_ && status == TacticalStatus::Normal && isPvNode && ply == 2 && depth <= 2 &&
        alpha < kMateThreshold && beta > -kMateThreshold &&
        evaluator_->evaluateCurrent(sideToMove) >= kPvVcfTriggerEval) {
        VcfLimits probeLimits{};
        probeLimits.maxPlies = kPvVcfMaxPlies;
        probeLimits.deadline = hardDeadline_;
        probeLimits.maxNodes = kPvVcfMaxNodes;

        const VcfResult probe =
            vcfSearcher_.findWinningVcfInPlace(board, sideToMove, probeLimits);
        if (probe.timedOut) {
            timeUp_ = true;
            return 0;
        }
        if (probe.found && !probe.pv.empty()) {
            const int extraPlies = (probe.finalThreatCount > 0) ? 2 : 0;
            const int matePly = ply + static_cast<int>(probe.pv.size()) + extraPlies;
            const int winScore = kMateScore - matePly;
            pvTable_[p][0] = probe.firstMove;
            pvLength_[p] = 1;
            tt_.store(hashKey, winScore, depth, TTBound::Exact, probe.firstMove, ply);
            return winScore;
        }
    }

    const int ext =
        (status == TacticalStatus::ForcedDefense && extensions < kMaxExtensions &&
         ply < kMaxPly - 4)
            ? 1
            : 0;

    // Tiered Tactical-First Move Ordering:
    // 1. TT move (10,000,000)
    // 2. Four threats & Open-3 blocks (score >= 3200 -> 500,000 + score)
    // 3. Open-3 attacks & defenses (score >= 2200 -> 200,000 + score)
    // 4. Killer 0 (100,000), Countermove (95,000), Killer 1 (90,000)
    // 5. Quiet moves (score + history)
    // Guarantees tactical moves are ALWAYS searched before quiet killers/history!
    bool ttMoveSeen = false;

    std::array<int, kBoardCells> orderScores{};
    for (int i = 0; i < count; ++i) {
        const std::size_t idx = static_cast<std::size_t>(i);
        const Move m = moves[idx].move;
        const int hScore = moves[idx].score;
        int ord = hScore;
        if (ttMove.isValid() && m == ttMove) {
            ord = 10000000;
            ttMoveSeen = true;
        } else if (hScore >= kFourThreatThreshold) {
            ord = 500000 + hScore;
        } else if (hScore >= kOpenThreeThreshold) {
            ord = 200000 + hScore;
        } else {
            if (m == k0) {
                ord = 100000 + hScore;
            } else if (kEnableCountermoveAndMalus && cm.isValid() && m == cm) {
                ord = 95000 + hScore;
            } else if (m == k1) {
                ord = 90000 + hScore;
            } else {
                ord = hScore + history_[cIdx][cellIndex(m)];
            }
        }
        orderScores[idx] = ord;
    }

    if (ttMove.isValid() && !ttMoveSeen && !ttDeferredDone && status == TacticalStatus::Normal &&
        count < kBoardCells) {
        const std::size_t idx = static_cast<std::size_t>(count);
        const int hScore = moveGenerator_.heuristicMoveScore(board, ttMove, sideToMove);
        moves[idx] = ScoredMove{ttMove, hScore};
        orderScores[idx] = 10000000;
        ++count;
    }

    const int moveCap = (status == TacticalStatus::ForcedDefense)
                            ? 1
                            : ((depth >= 4) ? 18 : ((depth >= 2) ? 15 : 12));

    for (int i = 0; i < count; ++i) {
        // Incremental selection sort: pick highest-ordered move next.
        int bestIdx = i;
        int bestOrd = orderScores[static_cast<std::size_t>(i)];
        for (int j = i + 1; j < count; ++j) {
            const int candOrd = orderScores[static_cast<std::size_t>(j)];
            if (candOrd > bestOrd) {
                bestOrd = candOrd;
                bestIdx = j;
            }
        }
        if (bestIdx != i) {
            std::swap(moves[static_cast<std::size_t>(i)], moves[static_cast<std::size_t>(bestIdx)]);
            std::swap(orderScores[static_cast<std::size_t>(i)],
                      orderScores[static_cast<std::size_t>(bestIdx)]);
        }

        const ScoredMove sm = moves[static_cast<std::size_t>(i)];
        const Move m = sm.move;
        const bool isFourTactical = (sm.score >= kFourThreatThreshold);
        const bool isOpenThreeTactical = (sm.score >= kOpenThreeThreshold);

        if (ttDeferredDone && m == ttMove) {
            continue;  // already searched before candidate generation
        }

        if (legalTried >= moveCap && !isFourTactical && !isOpenThreeTactical) {
            break;
        }

        // Threat-aware pruning (shallow): vs. an opponent open three, only open-three
        // defenses/counter-attacks (sm.score >= 2200, incl. the `W.BBB.` split-block) and the TT
        // move are searched. `legalTried > 0` guarantees at least one move is always searched.
        if (threatAware && depth <= 2 && legalTried > 0 && !isOpenThreeTactical &&
            m != ttMove) {
            continue;
        }

        if (lazyForbidden && status == TacticalStatus::Normal && m != ttMove &&
            renjuChecker_.isForbidden(board, m, sideToMove)) {
            continue;
        }

        // 100% Sound Instant Win Cutoff (status == Normal means opponent has NO 4 right now):
        // If `m` creates a legal Open Four / White Double Four, OR a White Forbidden-Point Trap,
        // `sideToMove` wins immediately in 3 plies without needing to expand any child nodes!
        if (status == TacticalStatus::Normal && provesInstantWin(m, sm.score, legalTried)) {
            const int winScore = kMateScore - (ply + 3);
            pvTable_[p][0] = m;
            pvLength_[p] = 1;
            tt_.store(hashKey, winScore, std::max(depth, 1), TTBound::Exact, m, ply);
            return winScore;
        }

        if (!board.makeMove(m, sideToMove)) {
            continue;
        }
        evaluator_->onMakeMove(board, m, sideToMove);

        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
            pvLength_[p + 1U] = 0;
        } else {
            const int nextDepth = depth - 1 + ext;
            if (legalTried == 0) {
                score = -negamax(board, opp, nextDepth, -beta, -alpha, ply + 1, extensions + ext);
            } else {
                const bool isCountermove =
                    (kEnableCountermoveAndMalus && cm.isValid() && m == cm);
                const bool canReduce =
                    (legalTried >= 3 && nextDepth >= 2 && ext == 0 && !isOpenThreeTactical &&
                     m != k0 && m != k1 && !isCountermove);
                const int baseReduction =
                    !canReduce ? 0 : ((legalTried >= 8 && nextDepth >= 4 && !isPvNode) ? 2 : 1);
                // Threat-aware extra LMR: non-defending quiet moves while the opponent holds an
                // open three (depth >= 3 only; reducedDepth is kept >= 1).
                const int threatReduction =
                    (canReduce && threatAware && depth >= 3 && !isOpenThreeTactical) ? 2 : 0;
                const int reduction = baseReduction + threatReduction;
                const int reducedDepth =
                    (reduction > 0) ? std::max(1, nextDepth - reduction) : nextDepth;

                score = -negamax(board, opp, reducedDepth, -alpha - 1, -alpha, ply + 1,
                                 extensions + ext);
                if (!timeUp_ && canReduce && score > alpha) {
                    score = -negamax(board, opp, nextDepth, -alpha - 1, -alpha, ply + 1,
                                     extensions + ext);
                }
                if (!timeUp_ && score > alpha && score < beta) {
                    score = -negamax(board, opp, nextDepth, -beta, -alpha, ply + 1,
                                     extensions + ext);
                }
            }
        }

        board.unmakeMove();
        evaluator_->onUnmakeMove(board, m, sideToMove);

        if (timeUp_) {
            return 0;
        }

        ++legalTried;

        if (score > bestScore) {
            bestScore = score;
            bestMove = m;

            if (score > alpha) {
                alpha = score;

                pvTable_[p][0] = m;
                const int childLen = pvLength_[p + 1U];
                for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                    pvTable_[p][static_cast<std::size_t>(k + 1)] =
                        pvTable_[p + 1U][static_cast<std::size_t>(k)];
                }
                pvLength_[p] = std::min(childLen + 1, kMaxPly);

                if (alpha >= beta) {
                    if (!isOpenThreeTactical) {
                        recordKiller(ply, m);
                        recordHistory(sideToMove, m, depth);
                        if constexpr (kEnableCountermoveAndMalus) {
                            if (prevMove.isValid()) {
                                countermoves_[cIdx][cellIndex(prevMove)] = m;
                            }
                            for (int qi = 0; qi < quietCount; ++qi) {
                                penalizeHistory(sideToMove,
                                                quietTried[static_cast<std::size_t>(qi)], depth);
                            }
                        }
                    }
                    break;
                }
            }
        }

        if constexpr (kEnableCountermoveAndMalus) {
            if (!isOpenThreeTactical && quietCount < 32) {
                quietTried[static_cast<std::size_t>(quietCount++)] = m;
            }
        }
    }

    if (legalTried == 0) {
        const std::vector<Move> fallback = moveGenerator_.generate(board, sideToMove);
        if (fallback.empty()) {
            return 0;
        }
        const Move m = fallback.front();
        if (!board.makeMove(m, sideToMove)) {
            return 0;
        }
        evaluator_->onMakeMove(board, m, sideToMove);
        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
        } else {
            score = -negamax(board, opp, depth - 1, -beta, -alpha, ply + 1, extensions);
        }
        board.unmakeMove();
        evaluator_->onUnmakeMove(board, m, sideToMove);
        if (timeUp_) {
            return 0;
        }
        bestScore = score;
        bestMove = m;
    }

    if (!timeUp_) {
        TTBound bound = TTBound::Exact;
        if (bestScore <= origAlpha) {
            bound = TTBound::Upper;
        } else if (bestScore >= beta) {
            bound = TTBound::Lower;
        }
        tt_.store(hashKey, bestScore, depth, bound, bestMove, ply);
    }

    return bestScore;
}

VcfSearchStrategy::RootSearchOutcome VcfSearchStrategy::searchRoot(
    Board& board, Stone sideToMove, int depth, int alpha, int beta,
    const std::vector<Move>& rootOrder) {
    RootSearchOutcome outcome{};
    outcome.bestMove = rootOrder.front();
    outcome.bestScore = -kInfScore;
    outcome.scoredMoves.reserve(rootOrder.size());

    const int origAlpha = alpha;
    const Stone opp = opposite(sideToMove);
    int legalIdx = 0;

    for (std::size_t i = 0; i < rootOrder.size(); ++i) {
        const Move m = rootOrder[i];
        if (!isLegalMove(board, m, sideToMove)) {
            continue;
        }

        if (!board.makeMove(m, sideToMove)) {
            continue;
        }
        evaluator_->onMakeMove(board, m, sideToMove);

        ++nodes_;
        int score = 0;
        bool exact = false;
        // depth 1: every root move gets a full (-beta, -origAlpha) window => exact scores.
        const int searchAlpha = (depth == 1) ? origAlpha : alpha;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - 1;
            pvLength_[1] = 0;
            exact = true;
        } else if (legalIdx == 0 || depth == 1) {
            score = -negamax(board, opp, depth - 1, -beta, -searchAlpha, 1, 0);
            exact = (score > searchAlpha && score < beta);
        } else {
            score = -negamax(board, opp, depth - 1, -alpha - 1, -alpha, 1, 0);
            if (!timeUp_ && score > alpha && score < beta) {
                score = -negamax(board, opp, depth - 1, -beta, -alpha, 1, 0);
                exact = (score > alpha && score < beta);
            }
        }

        board.unmakeMove();
        evaluator_->onUnmakeMove(board, m, sideToMove);

        if (timeUp_) {
            return outcome;
        }

        if (legalIdx == 0) {
            outcome.firstMoveCompleted = true;
        }
        ++legalIdx;

        outcome.scoredMoves.push_back(ScoredMove{m, score});
        outcome.scoredExact.push_back(exact ? 1U : 0U);

        if (score > outcome.bestScore) {
            outcome.bestScore = score;
            outcome.bestMove = m;

            outcome.pv.clear();
            outcome.pv.push_back(m);
            const int childLen = pvLength_[1];
            for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                outcome.pv.push_back(pvTable_[1][static_cast<std::size_t>(k)]);
            }
        }

        if (score > alpha) {
            alpha = score;
            if (alpha >= beta) {
                break;
            }
        }
    }

    outcome.completedFull = !timeUp_;

    if (outcome.completedFull && legalIdx > 0) {
        TTBound bound = TTBound::Exact;
        if (outcome.bestScore <= origAlpha) {
            bound = TTBound::Upper;
        } else if (outcome.bestScore >= beta) {
            bound = TTBound::Lower;
        }
        tt_.store(board.hashForSide(sideToMove), outcome.bestScore, depth, bound, outcome.bestMove,
                  0);
    }

    return outcome;
}

SearchResult VcfSearchStrategy::chooseMove(const Board& board, Stone sideToMove,
                                           const SearchContext& ctx) {
    SearchResult result{};
    result.stats.turn = ctx.turnNumber;
    result.stats.depth = 1;
    result.stats.vcf = false;
    result.stats.ttHitRate = 0.0;

    timeManager_.startTurn(ctx);
    const TimePoint startPoint = timeManager_.startPoint();
    hardDeadline_ = timeManager_.hardDeadline();
    softDeadline_ = timeManager_.currentSoftDeadline();
    maxNodes_ = ctx.maxNodes;
    enableVcf_ = ctx.enableVcf;

    tt_.newGeneration();
    tt_.resetStats();
    vcfSearcher_.newTurn();
    ageHistory();
    for (auto& arr : countermoves_) {
        arr.fill(kInvalidMove);
    }
    for (auto& k : killers_) {
        k[0] = kInvalidMove;
        k[1] = kInvalidMove;
    }

    timeUp_ = false;
    nodes_ = 0ULL;
    nextTimeCheck_ = 0ULL;
    pvLength_.fill(0);

    // 0. Deterministic Opening Book (D4-symmetric OpeningBook; disabled by --no-book).
    const Move openingMove =
        ctx.enableBook ? chooseOpeningMove(board, sideToMove) : kInvalidMove;
    if (openingMove.isValid()) {
        result.move = openingMove;
        result.stats.candidates = 1;
        result.stats.depth = 1;
        result.stats.nodes = 1ULL;
        result.stats.score = 0;
        result.stats.pv = {openingMove};
        result.stats.topMoves = {ScoredMove{openingMove, 0}};
        result.stats.timeMs = computeElapsedMs(startPoint);
        result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
        return result;
    }

    // 1. Candidate Generation & Single-Candidate / Immediate-Win Shortcut.
    const std::vector<Move> candidates = moveGenerator_.generate(board, sideToMove);
    result.stats.candidates = static_cast<int>(candidates.size());

    if (candidates.empty()) {
        result.move = kInvalidMove;
        return result;
    }

    Board work = board;
    evaluator_->reset(work);

    if (candidates.size() == 1U ||
        winChecker_.wouldWin(work, candidates.front(), sideToMove)) {
        const Move m = candidates.front();
        work.makeMove(m, sideToMove);
        evaluator_->onMakeMove(work, m, sideToMove);
        int score = 0;
        if (winChecker_.checkWin(work, m, sideToMove)) {
            score = kMateScore - 1;
        } else {
            score = -evaluator_->evaluateCurrent(opposite(sideToMove));
        }
        work.unmakeMove();
        evaluator_->onUnmakeMove(work, m, sideToMove);

        result.move = m;
        result.stats.depth = 1;
        result.stats.nodes = 1ULL;
        result.stats.score = score;
        result.stats.pv = {m};
        result.stats.topMoves = {ScoredMove{m, score}};
        result.stats.ttHitRate = tt_.hitRate();
        result.stats.timeMs = computeElapsedMs(startPoint);
        result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
        return result;
    }

    // 2. Integrated Attack + Defense VCF Budget: strictly <= min(25% of turn budget, 400ms).
    const auto turnBudgetMs = std::max<std::int64_t>(
        0, std::chrono::duration_cast<std::chrono::milliseconds>(hardDeadline_ - startPoint)
               .count());
    const std::int64_t totalVcfBudgetMs =
        enableVcf_
            ? std::min<std::int64_t>(turnBudgetMs / 4, static_cast<std::int64_t>(kMaxVcfBudgetMs))
            : 0;
    const TimePoint vcfStart = Clock::now();
    const TimePoint vcfDeadline =
        std::min(hardDeadline_, vcfStart + std::chrono::milliseconds(totalVcfBudgetMs));
    auto capStageNodes = [&](std::uint64_t defaultCap) noexcept -> std::uint64_t {
        if (maxNodes_ == 0ULL) {
            return defaultCap;
        }
        const std::uint64_t quarter = std::max<std::uint64_t>(500ULL, maxNodes_ / 4ULL);
        return std::min(defaultCap, quarter);
    };

    // 2a. Attack VCF (up to min(250ms, 65% of VCF budget)).
    if (totalVcfBudgetMs > 0 && vcfStart < vcfDeadline) {
        const std::int64_t attackBudgetMs = std::min<std::int64_t>(
            static_cast<std::int64_t>(kAttackVcfCapMs),
            std::max<std::int64_t>(1, (totalVcfBudgetMs * 65) / 100));
        VcfLimits attackLimits{};
        attackLimits.maxPlies = kAttackVcfMaxPlies;
        attackLimits.deadline =
            std::min(vcfDeadline, vcfStart + std::chrono::milliseconds(attackBudgetMs));
        attackLimits.maxNodes = capStageNodes(160000ULL);

        const VcfResult attackVcf =
            vcfSearcher_.findWinningVcfInPlace(work, sideToMove, attackLimits);
        nodes_ += attackVcf.nodes;

        if (attackVcf.found && attackVcf.firstMove.isValid() &&
            isLegalMove(work, attackVcf.firstMove, sideToMove)) {
            const int pvLen = std::max(1, static_cast<int>(attackVcf.pv.size()));
            const int matePlies = pvLen + ((attackVcf.finalThreatCount > 0) ? 2 : 0);
            const int vcfScore = kMateScore - matePlies;

            result.move = attackVcf.firstMove;
            result.stats.vcf = true;
            result.stats.depth = pvLen;
            result.stats.nodes = std::max<std::uint64_t>(nodes_, 1ULL);
            result.stats.score = vcfScore;
            result.stats.pv = attackVcf.pv;
            result.stats.topMoves = {ScoredMove{attackVcf.firstMove, vcfScore}};
            result.stats.ttHitRate = tt_.hitRate();
            result.stats.timeMs = computeElapsedMs(startPoint);
            result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
            return result;
        }
    }

    // Build initial rootOrder (up to kMaxRootMoves).
    const std::size_t rootCount =
        std::min<std::size_t>(candidates.size(), static_cast<std::size_t>(kMaxRootMoves));
    std::vector<Move> rootOrder(candidates.begin(),
                                candidates.begin() + static_cast<std::ptrdiff_t>(rootCount));

    // 2b. Defense VCF Detection & Active Refutation Filtering (remaining VCF budget <= vcfDeadline).
    bool opponentHadVcf = false;
    if (totalVcfBudgetMs > 0 && Clock::now() < vcfDeadline) {
        VcfLimits defLimits{};
        defLimits.maxPlies = kDefenseVcfMaxPlies;
        defLimits.deadline = vcfDeadline;
        defLimits.maxNodes = capStageNodes(60000ULL);

        const OpponentVcfAnalysis oppVcf =
            vcfSearcher_.analyzeOpponentVcf(work, sideToMove, defLimits);
        nodes_ += oppVcf.nodes;

        if (oppVcf.opponentHasVcf) {
            opponentHadVcf = true;
            const Stone opp = opposite(sideToMove);

            std::vector<Move> verifyList;
            verifyList.reserve(rootOrder.size() + oppVcf.urgentDefenseMoves.size());
            for (const Move m : oppVcf.urgentDefenseMoves) {
                if (isLegalMove(work, m, sideToMove) &&
                    std::find(verifyList.begin(), verifyList.end(), m) == verifyList.end()) {
                    verifyList.push_back(m);
                }
            }
            for (const Move m : rootOrder) {
                if (std::find(verifyList.begin(), verifyList.end(), m) == verifyList.end()) {
                    verifyList.push_back(m);
                }
            }

            std::vector<Move> verifiedRefuters;
            std::vector<Move> untestedUrgent;
            verifiedRefuters.reserve(verifyList.size());

            const bool ownForbidOverline =
                (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
            const bool oppIsForbiddenColor = (opp == renjuChecker_.ruleConfig().forbiddenStone);

            for (const Move m : verifyList) {
                const bool isUrgent =
                    (std::find(oppVcf.urgentDefenseMoves.begin(), oppVcf.urgentDefenseMoves.end(),
                               m) != oppVcf.urgentDefenseMoves.end());

                if (Clock::now() >= vcfDeadline) {
                    if (isUrgent) {
                        untestedUrgent.push_back(m);
                    }
                    continue;
                }

                const MoveThreatInfo threatInfo =
                    VcfSearcher::analyzeMoveThreats(work, m, sideToMove, ownForbidOverline);

                if (!work.makeMove(m, sideToMove)) {
                    continue;
                }

                if (threatInfo.isImmediateWin || winChecker_.checkWin(work, m, sideToMove)) {
                    work.unmakeMove();
                    verifiedRefuters.push_back(m);
                    continue;
                }

                Move oppImmediateWin = kInvalidMove;
                if (vcfSearcher_.hasImmediateWin(work, opp, oppImmediateWin)) {
                    work.unmakeMove();
                    continue;
                }

                if (threatInfo.threatCount >= 2) {
                    // Unstoppable open-4 / White double-4 (opp has no immediate 5-win).
                    work.unmakeMove();
                    verifiedRefuters.push_back(m);
                    continue;
                }

                if (threatInfo.threatCount == 1) {
                    const Move forcedReply = threatInfo.threats[0];

                    // White forbidden-point trap: opp cannot legally block `forcedReply`.
                    if (oppIsForbiddenColor &&
                        renjuChecker_.isForbidden(work, forcedReply, opp)) {
                        work.unmakeMove();
                        verifiedRefuters.push_back(m);
                        continue;
                    }

                    // Counter-four: simulate opp's forced block `forcedReply` before verifying
                    // whether opp still has an immediate threat or winning VCF.
                    // NOTE (intentionally conservative): after `m` (ours) + `forcedReply` (opp)
                    // it is OUR turn again, so this filter asks "does opp still own a winning
                    // VCF if it were to move"; a timeout/node-limit keeps `m` unverified rather
                    // than dropping it, and any found VCF discards `m` as a refutation.
                    if (!forcedReply.isValid() || !work.makeMove(forcedReply, opp)) {
                        work.unmakeMove();
                        continue;
                    }

                    // If opp playing `forcedReply` wins immediately, `m` is a blunder.
                    if (winChecker_.checkWin(work, forcedReply, opp)) {
                        work.unmakeMove();
                        work.unmakeMove();
                        continue;
                    }

                    VcfLimits checkLimits{};
                    checkLimits.maxPlies = 18;
                    checkLimits.deadline = vcfDeadline;
                    checkLimits.maxNodes = capStageNodes(12000ULL);

                    const VcfResult stillVcf =
                        vcfSearcher_.findWinningVcfInPlace(work, opp, checkLimits);
                    nodes_ += stillVcf.nodes;
                    work.unmakeMove();
                    work.unmakeMove();

                    if (stillVcf.timedOut || stillVcf.nodeLimitHit) {
                        if (isUrgent) {
                            untestedUrgent.push_back(m);
                        }
                    } else if (!stillVcf.found) {
                        verifiedRefuters.push_back(m);
                    }
                    continue;
                }

                VcfLimits checkLimits{};
                checkLimits.maxPlies = 18;
                checkLimits.deadline = vcfDeadline;
                checkLimits.maxNodes = capStageNodes(12000ULL);

                const VcfResult stillVcf =
                    vcfSearcher_.findWinningVcfInPlace(work, opp, checkLimits);
                nodes_ += stillVcf.nodes;
                work.unmakeMove();

                if (stillVcf.timedOut || stillVcf.nodeLimitHit) {
                    if (isUrgent) {
                        untestedUrgent.push_back(m);
                    }
                } else if (!stillVcf.found) {
                    verifiedRefuters.push_back(m);
                }
            }

            if (!verifiedRefuters.empty()) {
                std::stable_sort(
                    verifiedRefuters.begin(), verifiedRefuters.end(),
                    [&](Move a, Move b) {
                        const bool aUrg =
                            std::find(oppVcf.urgentDefenseMoves.begin(),
                                      oppVcf.urgentDefenseMoves.end(),
                                      a) != oppVcf.urgentDefenseMoves.end();
                        const bool bUrg =
                            std::find(oppVcf.urgentDefenseMoves.begin(),
                                      oppVcf.urgentDefenseMoves.end(),
                                      b) != oppVcf.urgentDefenseMoves.end();
                        const int scoreA =
                            moveGenerator_.heuristicMoveScore(work, a, sideToMove) +
                            (aUrg ? 5000 : 0);
                        const int scoreB =
                            moveGenerator_.heuristicMoveScore(work, b, sideToMove) +
                            (bUrg ? 5000 : 0);
                        return scoreA > scoreB;
                    });

                rootOrder = std::move(verifiedRefuters);
                for (const Move m : untestedUrgent) {
                    if (std::find(rootOrder.begin(), rootOrder.end(), m) == rootOrder.end()) {
                        rootOrder.push_back(m);
                    }
                }
            } else if (!oppVcf.urgentDefenseMoves.empty()) {
                std::vector<Move> promoted;
                promoted.reserve(rootOrder.size() + oppVcf.urgentDefenseMoves.size());
                for (const Move m : oppVcf.urgentDefenseMoves) {
                    if (isLegalMove(work, m, sideToMove) &&
                        std::find(promoted.begin(), promoted.end(), m) == promoted.end()) {
                        promoted.push_back(m);
                    }
                }
                for (const Move m : rootOrder) {
                    if (std::find(promoted.begin(), promoted.end(), m) == promoted.end()) {
                        promoted.push_back(m);
                    }
                }
                if (promoted.size() > static_cast<std::size_t>(kMaxRootMoves)) {
                    promoted.resize(static_cast<std::size_t>(kMaxRootMoves));
                }
                rootOrder = std::move(promoted);
            }
        }
    }

    // 2b-2. Defense VCT (1-step opponent Open-3 -> VCF detection), tightly capped at 60ms / 20000 nodes.
    bool opponentHadVct = false;
    if constexpr (kEnableDefenseVct) {
        if (!opponentHadVcf && totalVcfBudgetMs > 0) {
            const TimePoint defVctStart = Clock::now();
            if (defVctStart < vcfDeadline) {
                const Stone opp = opposite(sideToMove);
                const std::vector<Move> oppCandidates = moveGenerator_.generate(work, opp);
                VcfLimits defVctLimits{};
                defVctLimits.maxPlies = 10;
                defVctLimits.deadline =
                    std::min(vcfDeadline, defVctStart + std::chrono::milliseconds(60));
                defVctLimits.maxNodes = capStageNodes(20000ULL);

                const OpponentVcfAnalysis oppVct = vcfSearcher_.analyzeOpponentVct(
                    work, sideToMove, oppCandidates, defVctLimits);
                nodes_ += oppVct.nodes;

                if (oppVct.opponentHasVcf && !oppVct.urgentDefenseMoves.empty()) {
                    opponentHadVct = true;
                    std::vector<Move> promoted;
                    promoted.reserve(rootOrder.size() + oppVct.urgentDefenseMoves.size());
                    for (const Move m : oppVct.urgentDefenseMoves) {
                        if (isLegalMove(work, m, sideToMove) &&
                            std::find(promoted.begin(), promoted.end(), m) == promoted.end()) {
                            promoted.push_back(m);
                        }
                    }
                    for (const Move m : rootOrder) {
                        if (std::find(promoted.begin(), promoted.end(), m) == promoted.end()) {
                            promoted.push_back(m);
                        }
                    }
                    if (promoted.size() > static_cast<std::size_t>(kMaxRootMoves)) {
                        promoted.resize(static_cast<std::size_t>(kMaxRootMoves));
                    }
                    if (!promoted.empty()) {
                        rootOrder = std::move(promoted);
                    }
                }
            }
        }
    }

    // 2c. 1-Step Attack VCT (Open-3 -> all legal defenses & counter-fours -> forced VCF).
    // Strictly inside the remaining VCF budget (<= min(90ms, remaining vcfDeadline)).
    if (!opponentHadVcf && totalVcfBudgetMs > 0) {
        const TimePoint vctStart = Clock::now();
        if (vctStart < vcfDeadline) {
            VcfLimits vctLimits{};
            vctLimits.maxPlies = 10;
            vctLimits.deadline =
                std::min(vcfDeadline, vctStart + std::chrono::milliseconds(90));
            vctLimits.maxNodes = capStageNodes(35000ULL);

            const VcfResult attackVct =
                vcfSearcher_.findWinningVctInPlace(work, sideToMove, rootOrder, vctLimits);
            nodes_ += attackVct.nodes;

            if (attackVct.found && attackVct.firstMove.isValid() &&
                isLegalMove(work, attackVct.firstMove, sideToMove)) {
                const int pvLen = std::max(3, static_cast<int>(attackVct.pv.size()));
                const int vctScore = kMateScore - (pvLen + 2);

                result.move = attackVct.firstMove;
                result.stats.vcf = true;
                result.stats.depth = pvLen;
                result.stats.nodes = std::max<std::uint64_t>(nodes_, 1ULL);
                result.stats.score = vctScore;
                result.stats.pv = attackVct.pv;
                result.stats.topMoves = {ScoredMove{attackVct.firstMove, vctScore}};
                result.stats.ttHitRate = tt_.hitRate();
                result.stats.timeMs = computeElapsedMs(startPoint);
                result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
                return result;
            }
        }
    }

    // If Defense VCF narrowed the only surviving move to 1 non-counter-four refutation,
    // play it immediately. Counter-four moves are NEVER short-circuited without Alpha-Beta
    // verification (keep them in `rootOrder` for Alpha-Beta to verify safely).
    if (rootOrder.size() == 1U) {
        const Move m = rootOrder.front();
        const bool ownForbidOverline =
            (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
        const MoveThreatInfo singleInfo =
            VcfSearcher::analyzeMoveThreats(work, m, sideToMove, ownForbidOverline);
        const bool isCounterFour = (!singleInfo.isImmediateWin && singleInfo.threatCount == 1);
        if (!isCounterFour) {
            work.makeMove(m, sideToMove);
            evaluator_->onMakeMove(work, m, sideToMove);
            const int score = -evaluator_->evaluateCurrent(opposite(sideToMove));
            work.unmakeMove();
            evaluator_->onUnmakeMove(work, m, sideToMove);

            result.move = m;
            result.stats.depth = 1;
            result.stats.nodes = std::max<std::uint64_t>(nodes_, 1ULL);
            result.stats.score = score;
            result.stats.pv = {m};
            result.stats.topMoves = {ScoredMove{m, score}};
            result.stats.ttHitRate = tt_.hitRate();
            result.stats.timeMs = computeElapsedMs(startPoint);
            result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
            return result;
        }
    }

    // 3. Promote prior-turn TT best move to front of rootOrder if legal and present.
    if (!opponentHadVcf && !opponentHadVct) {
        int dummyScore = 0;
        Move rootTtMove = kInvalidMove;
        (void)tt_.probe(work.hashForSide(sideToMove), 0, -kInfScore, kInfScore, 0, dummyScore,
                        rootTtMove);
        if (rootTtMove.isValid() && isLegalMove(work, rootTtMove, sideToMove)) {
            auto it = std::find(rootOrder.begin(), rootOrder.end(), rootTtMove);
            if (it != rootOrder.end()) {
                std::rotate(rootOrder.begin(), it, it + 1);
            }
        }
    }

    // 4. Main Iterative Deepening + TT + Incremental Evaluator + Tactical-First Ordering.
    Move completedMove = rootOrder.front();
    int completedScore = 0;
    int completedDepth = 0;
    std::vector<Move> completedPv = {completedMove};
    std::vector<ScoredMove> completedTopMoves = {ScoredMove{completedMove, 0}};

    Move prevBestMove = kInvalidMove;
    int prevScore = 0;
    int stableCount = 0;
    std::array<int, kBoardCells> prevRootEstimate{};
    std::array<bool, kBoardCells> hasPrevRootEstimate{};

    for (int depth = 1; depth <= maxDepth_; ++depth) {
        if (Clock::now() >= hardDeadline_ || (maxNodes_ > 0ULL && nodes_ >= maxNodes_)) {
            break;
        }

        RootSearchOutcome outcome{};
        const bool useAspiration =
            (depth >= 4 && completedDepth >= 3 && std::abs(completedScore) < kMateThreshold);

        if (!useAspiration) {
            outcome = searchRoot(work, sideToMove, depth, -kInfScore, kInfScore, rootOrder);
            if (timeUp_) {
                if (outcome.firstMoveCompleted && outcome.bestMove.isValid() &&
                    isLegalMove(work, outcome.bestMove, sideToMove)) {
                    completedMove = outcome.bestMove;
                    completedScore = outcome.bestScore;
                    if (!outcome.pv.empty()) {
                        completedPv = outcome.pv;
                    }
                }
                break;
            }
        } else {
            int delta = 2500;
            int alpha = std::max(-kInfScore, completedScore - delta);
            int beta = std::min(kInfScore, completedScore + delta);
            bool fullWindowUsed = false;
            Move provenFailHighMove = kInvalidMove;
            int provenFailHighScore = -kInfScore;
            std::vector<Move> provenFailHighPv;

            while (true) {
                outcome = searchRoot(work, sideToMove, depth, alpha, beta, rootOrder);
                if (timeUp_) {
                    if (fullWindowUsed && outcome.firstMoveCompleted &&
                        outcome.bestMove.isValid() &&
                        isLegalMove(work, outcome.bestMove, sideToMove)) {
                        completedMove = outcome.bestMove;
                        completedScore = outcome.bestScore;
                        if (!outcome.pv.empty()) {
                            completedPv = outcome.pv;
                        }
                    } else if (provenFailHighMove.isValid() &&
                               isLegalMove(work, provenFailHighMove, sideToMove)) {
                        completedMove = provenFailHighMove;
                        completedScore = provenFailHighScore;
                        if (!provenFailHighPv.empty()) {
                            completedPv = provenFailHighPv;
                        }
                    }
                    break;
                }

                if (outcome.bestScore >= beta && outcome.bestMove.isValid() &&
                    isLegalMove(work, outcome.bestMove, sideToMove)) {
                    provenFailHighMove = outcome.bestMove;
                    provenFailHighScore = outcome.bestScore;
                    provenFailHighPv = outcome.pv;
                    // Promote the proven fail-high move immediately so the widened
                    // re-search (and the next depth) searches it first.
                    const auto fhIt =
                        std::find(rootOrder.begin(), rootOrder.end(), provenFailHighMove);
                    if (fhIt != rootOrder.end()) {
                        std::rotate(rootOrder.begin(), fhIt, fhIt + 1);
                    }
                }

                if (outcome.bestScore <= alpha && alpha > -kInfScore) {
                    delta *= 4;
                    if (delta >= 50000) {
                        alpha = -kInfScore;
                        beta = kInfScore;
                        fullWindowUsed = true;
                    } else {
                        alpha = std::max(-kInfScore, completedScore - delta);
                    }
                } else if (outcome.bestScore >= beta && beta < kInfScore) {
                    delta *= 4;
                    if (delta >= 50000) {
                        alpha = -kInfScore;
                        beta = kInfScore;
                        fullWindowUsed = true;
                    } else {
                        beta = std::min(kInfScore, completedScore + delta);
                    }
                } else {
                    break;
                }
            }

            if (timeUp_) {
                break;
            }
        }

        if (outcome.bestMove.isValid() && isLegalMove(work, outcome.bestMove, sideToMove)) {
            completedMove = outcome.bestMove;
            completedScore = outcome.bestScore;
            completedDepth = depth;
            if (!outcome.pv.empty()) {
                completedPv = outcome.pv;
            }
            if (!outcome.scoredMoves.empty()) {
                // Estimate each root move's score. Exact scores are used as-is. Bound-only moves
                // (null-window fail-low clamps near alpha) must NOT pollute ordering or the
                // second-best margin: use min(bound, previous-depth estimate) instead.
                std::vector<ScoredMove> sorted;
                std::vector<ScoredMove> exactSorted;
                sorted.reserve(outcome.scoredMoves.size());
                for (std::size_t si = 0; si < outcome.scoredMoves.size(); ++si) {
                    ScoredMove sm = outcome.scoredMoves[si];
                    const bool isExact = (si < outcome.scoredExact.size()) &&
                                         (outcome.scoredExact[si] != 0U);
                    const std::size_t ci = cellIndex(sm.move);
                    if (isExact || sm.move == completedMove) {
                        prevRootEstimate[ci] = sm.score;
                        hasPrevRootEstimate[ci] = true;
                        exactSorted.push_back(sm);
                    } else if (hasPrevRootEstimate[ci]) {
                        sm.score = std::min(sm.score, prevRootEstimate[ci]);
                        prevRootEstimate[ci] = sm.score;
                    } else {
                        prevRootEstimate[ci] = sm.score;
                        hasPrevRootEstimate[ci] = true;
                    }
                    sorted.push_back(sm);
                }
                std::stable_sort(sorted.begin(), sorted.end(),
                                 [](const ScoredMove& a, const ScoredMove& b) {
                                     return a.score > b.score;
                                 });
                std::stable_sort(exactSorted.begin(), exactSorted.end(),
                                 [](const ScoredMove& a, const ScoredMove& b) {
                                     return a.score > b.score;
                                 });
                const std::size_t topN = std::min<std::size_t>(sorted.size(), 5U);
                completedTopMoves.assign(sorted.begin(),
                                         sorted.begin() + static_cast<std::ptrdiff_t>(topN));

                // Next-iteration order: best move, then moves with exact scores (score desc),
                // then everything else in its previous relative order (fail-low moves keep
                // their earlier ordering information).
                std::vector<Move> nextOrder;
                nextOrder.reserve(rootOrder.size());
                nextOrder.push_back(completedMove);
                for (const ScoredMove& sm : exactSorted) {
                    if (sm.move != completedMove) {
                        nextOrder.push_back(sm.move);
                    }
                }
                for (const Move m : rootOrder) {
                    if (std::find(nextOrder.begin(), nextOrder.end(), m) == nextOrder.end()) {
                        nextOrder.push_back(m);
                    }
                }
                rootOrder = std::move(nextOrder);
            }
        }

        if (completedScore >= kMateThreshold ||
            (completedScore <= -kMateThreshold && depth >= 4)) {
            break;
        }

        const int secondBestScore =
            (completedTopMoves.size() >= 2U) ? completedTopMoves[1].score : (completedScore - 1000);

        if (maxNodes_ == 0ULL) {
            if constexpr (kEnableDynamicTime) {
                if (timeManager_.shouldStopAfterDepth(completedDepth, completedMove, prevBestMove,
                                                      completedScore, prevScore, secondBestScore,
                                                      stableCount)) {
                    break;
                }
            } else {
                const TimePoint now = Clock::now();
                if (now >= softDeadline_ || now >= hardDeadline_) {
                    break;
                }
            }
        } else if (Clock::now() >= hardDeadline_ || nodes_ >= maxNodes_) {
            break;
        }

        prevBestMove = completedMove;
        prevScore = completedScore;
    }

    if (!isLegalMove(work, completedMove, sideToMove)) {
        completedMove = candidates.front();
    }

    result.move = completedMove;
    result.stats.depth = std::max(completedDepth, 1);
    result.stats.nodes = std::max<std::uint64_t>(nodes_, 1ULL);
    result.stats.score = completedScore;
    result.stats.pv = completedPv;
    result.stats.topMoves = completedTopMoves;
    result.stats.ttHitRate = tt_.hitRate();
    result.stats.timeMs = computeElapsedMs(startPoint);
    result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);

    return result;
}

}  // namespace omok
