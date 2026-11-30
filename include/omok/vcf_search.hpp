#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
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

// Pure C++ Attack & Defense VCF (Victory by Continuous Fours) searcher.
// Enforces full RIF Renju rules (exact-5 priority, Black forbidden moves,
// White forbidden-point traps) and strict node/deadline cutoffs.
class VcfSearcher {
public:
    static constexpr std::size_t kFailCacheSize = 1U << 16U;  // 65,536 slots (~1 MB)
    static constexpr int kMaxVcfPlies = 24;
    static constexpr std::size_t kMaxFourCands = 64U;

    VcfSearcher(const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker);

    // Advances the per-turn failed-node cache generation in O(1).
    void newTurn() noexcept;

    // Searches for a forced winning VCF sequence for `attacker` from `board`.
    // Leaves `board` unchanged (works on an internal copy).
    VcfResult findWinningVcf(const Board& board, Stone attacker, const VcfLimits& limits);

    // Mutable-board overload for internal search reuse; always restores `board` to its
    // exact prior state before returning.
    VcfResult findWinningVcfInPlace(Board& board, Stone attacker, const VcfLimits& limits);

    // 1-step VCT (Open-3 -> all legal defenses & counter-fours -> forced VCF) proof search.
    // 100% sound: only returns found=true if every legal defense (including opponent counter-fours)
    // is refuted by a proven winning VCF within `limits`.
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

    bool searchRecursive(Board& board, Stone attacker, int ply, int maxPlies, Move lastAttackerMove,
                         std::array<Move, kMaxVcfPlies>& outPv, int& outPvLen,
                         std::array<Move, 2>& outFinalThreats, int& outFinalThreatCount);

    bool checkAbort() noexcept;
    bool probeFailCache(std::uint64_t key, int remainingPlies) const noexcept;
    void storeFailCache(std::uint64_t key, int remainingPlies) noexcept;

    int generateFourCandidates(const Board& board, Stone attacker, Move lastAttackerMove,
                               std::array<VcfCandidate, kMaxFourCands>& outCands) const noexcept;

    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;

    std::vector<FailEntry> failCache_;
    std::uint32_t generation_ = 1U;
    std::array<std::array<VcfCandidate, kMaxFourCands>, kMaxVcfPlies> candBuf_{};

    TimePoint deadline_{};
    std::uint64_t maxNodes_ = 0;
    std::uint64_t nodes_ = 0;
    int maxDepthReached_ = 0;
    bool timedOut_ = false;
    bool nodeLimitHit_ = false;
};

}  // namespace omok
