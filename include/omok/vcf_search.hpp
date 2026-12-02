#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "omok/board.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/types.hpp"
#include "omok/win_checker.hpp"

namespace omok {

struct VcfLimits {
    int maxPlies = 20;
    TimePoint deadline{};
    std::uint64_t maxNodes = 250000ULL;
    // Threat levels (open-three / quiet VCF-threat non-four threats) the VCT proof search may spend.
    // Default 1 (classic 1-step VCT); multi-step VCT was a net loss in SPRT, so it is opt-in.
    // 0 = VCF only; 1 = classic 1-step VCT; >=2 = multi-step threat-space search.
    int maxVctDepth = 1;
    // Use threshold-based df-pn VCT proof search (true) vs legacy depth-limited AND/OR DFS (false).
    // Opt-in: the default keeps the legacy VCT behaviour.
    bool useDfpn = false;
    // Allow quiet moves that create a pass-VCF threat in df-pn VCT search.
    bool enableQuietVcfThreats = true;
};

struct VcfResult {
    bool found = false;
    Move firstMove = kInvalidMove;
    std::vector<Move> pv;
    std::array<Move, 2> finalThreats = {kInvalidMove, kInvalidMove};
    int finalThreatCount = 0;
    std::uint64_t nodes = 0;
    int maxDepthReached = 0;
    bool timedOut = false;
    bool nodeLimitHit = false;
};

struct OpponentVcfAnalysis {
    bool opponentHasVcf = false;
    std::vector<Move> opponentPv;
    std::vector<Move> urgentDefenseMoves;
    std::uint64_t nodes = 0;
    bool timedOut = false;
};

struct MoveThreatInfo {
    bool isImmediateWin = false;
    bool isOverline = false;
    int threatCount = 0;
    std::array<Move, 2> threats = {kInvalidMove, kInvalidMove};
    int openThreeCount = 0;
};

class DfpnVctSearcher;

// Pure C++ Attack & Defense VCF (Victory by Continuous Fours) searcher.
// Enforces full RIF Renju rules (exact-5 priority, Black forbidden moves,
// White forbidden-point traps) and strict node/deadline cutoffs.
class VcfSearcher {
public:
    static constexpr std::size_t kFailCacheSize = 1U << 16U;  // 65,536 slots (~1 MB)
    static constexpr int kMaxVcfPlies = 24;
    static constexpr std::size_t kMaxFourCands = static_cast<std::size_t>(kBoardCells);
    static constexpr int kMaxVctDepth = 6;
    static constexpr int kVctMaxLevel = 40;

    VcfSearcher(const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker);
    ~VcfSearcher();
    VcfSearcher(const VcfSearcher&) = delete;
    VcfSearcher& operator=(const VcfSearcher&) = delete;

    // Advances the per-turn failed-node cache generation in O(1).
    void newTurn() noexcept;

    // Searches for a forced winning VCF sequence for `attacker` from `board`.
    // Leaves `board` unchanged (works on an internal copy).
    VcfResult findWinningVcf(const Board& board, Stone attacker, const VcfLimits& limits);

    // Mutable-board overload for internal search reuse; always restores `board` to its
    // exact prior state before returning.
    VcfResult findWinningVcfInPlace(Board& board, Stone attacker, const VcfLimits& limits);

    // Multi-step VCT (threat-space AND/OR proof search): attacker fours and open-three style
    // threats (up to `limits.maxVctDepth` of the latter), every legal defense (including all
    // defender counter-fours and, for Black defenders, skipping forbidden points) must be refuted.
    // Sound: returns found=true only for a complete proof within `limits`. `candidates` only
    // prioritizes root moves; the searcher also generates its own threat moves.
    VcfResult findWinningVctInPlace(Board& board, Stone attacker,
                                    const std::vector<Move>& candidates, const VcfLimits& limits);

    // Checks whether `opposite(defender)` has a winning VCF right now and collects
    // legal defensive candidate moves (VCF line squares, terminating threat cells,
    // and defender's own counter-four moves).
    OpponentVcfAnalysis analyzeOpponentVcf(const Board& board, Stone defender,
                                           const VcfLimits& limits);

    // Checks whether `opposite(defender)` has a proven 1-step VCT right now and collects
    // legal defensive candidate moves (VCT PV squares, +/-2 axis cells around the open-3,
    // and defender's own counter-four moves). Always restores `board` unchanged.
    OpponentVcfAnalysis analyzeOpponentVct(Board& board, Stone defender,
                                           const std::vector<Move>& oppCandidates,
                                           const VcfLimits& limits);

    // Static, non-mutating threat analysis of placing `attacker` on empty cell `m`.
    static MoveThreatInfo analyzeMoveThreats(const Board& board, Move m, Stone attacker,
                                             bool forbidOverline) noexcept;

    // Checks whether `attacker` playing `m` creates a White forbidden-point trap
    // (a single four whose unique blocking square is forbidden for `opposite(attacker)`).
    bool isForbiddenPointTrap(const Board& board, Move m, Stone attacker) const;

    // Collects all legal moves for `side` that create at least one four (or immediate win).
    std::vector<Move> collectFourCreatingMoves(const Board& board, Stone side) const;

    // Checks if `lastMove` (already placed for `stone`) created any immediate 5-threat
    // on the 4 lines passing through `lastMove`.
    bool createdImmediateWinThreat(const Board& board, Move lastMove, Stone stone) const noexcept;

    // Checks if `side` currently has any immediate winning move on `board`.
    bool hasImmediateWin(const Board& board, Stone side, Move& outWinMove) const noexcept;

private:
    struct FailEntry {
        std::uint64_t key = 0;
        std::uint32_t generation = 0;
        std::uint8_t failedRemainingPlies = 0;
        std::uint8_t padding[3] = {0, 0, 0};
    };

    struct VcfCandidate {
        Move move = kInvalidMove;
        MoveThreatInfo info{};
        int priority = 0;
    };

    struct CellList {
        std::array<Move, 64> v{};
        int n = 0;
        bool overflow = false;
        void add(Move m) noexcept {
            for (int i = 0; i < n; ++i) {
                if (v[static_cast<std::size_t>(i)] == m) {
                    return;
                }
            }
            if (n >= static_cast<int>(v.size())) {
                overflow = true;
                return;
            }
            v[static_cast<std::size_t>(n++)] = m;
        }
    };

    struct VctMove {
        Move move = kInvalidMove;
        int priority = 0;
        bool isFour = false;
    };

    bool searchRecursive(Board& board, Stone attacker, int ply, int maxPlies, Move lastAttackerMove,
                         std::array<Move, kMaxVcfPlies>& outPv, int& outPvLen,
                         std::array<Move, 2>& outFinalThreats, int& outFinalThreatCount);

    bool checkAbort() noexcept;
    bool probeFailCache(std::uint64_t key, int remainingPlies) const noexcept;
    void storeFailCache(std::uint64_t key, int remainingPlies) noexcept;

    // Attacker `m` is a legal single four (`info.threatCount == 1`). Plays it, the defender's
    // forced block, and (if that block makes a defender four) the attacker's forced counter-block.
    bool playFour(Board& board, Stone attacker, Move m, const MoveThreatInfo& info, int ply,
                  int maxPlies, std::array<Move, kMaxVcfPlies>& outPv, int& outPvLen,
                  std::array<Move, 2>& outFinalThreats, int& outFinalThreatCount);

    int generateFourCandidates(const Board& board, Stone attacker, Move lastAttackerMove,
                               VcfCandidate* outCands) const noexcept;

    // Distinct cells (max 2 reported) where `stone` would complete a legal five on the lines
    // through `last`. Black (forbidden colour) needs an exact five; White wins with overlines.
    int fiveCellsAround(const Board& board, Move last, Stone stone,
                        std::array<Move, 2>& out) const noexcept;

    bool runSubVcf(Board& board, Stone attacker, int maxPlies, std::uint64_t nodeCap,
                   std::vector<Move>* pv, bool& truncated);
    bool vctAttackNode(Board& board, Stone attacker, Move last, int depth, int level,
                       const CellList& carry, std::vector<Move>* pv, bool& truncated);
    bool vctDefendNode(Board& board, Stone attacker, Move last, const CellList& carry, int depth,
                       int level, std::vector<Move>* pv, bool& truncated);

    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;

    std::vector<FailEntry> failCache_;
    std::uint32_t generation_ = 1U;
    std::vector<VcfCandidate> candBuf_;  // kMaxVcfPlies * kMaxFourCands, row = ply
    std::vector<VctMove> vctBuf_;        // kVctMaxLevel * kBoardCells, row = level
    std::unique_ptr<DfpnVctSearcher> dfpnSearcher_;
    const std::vector<Move>* vctHints_ = nullptr;
    int vctSubPlies_ = 10;
    std::uint64_t vctSubNodes_ = 1000ULL;
    std::uint64_t timeCheckMask_ = 255ULL;

    TimePoint deadline_{};
    std::uint64_t maxNodes_ = 0;
    std::uint64_t nodes_ = 0;
    int maxDepthReached_ = 0;
    bool timedOut_ = false;
    bool nodeLimitHit_ = false;
};

}  // namespace omok
