#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "omok/board.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/types.hpp"
#include "omok/vcf_search.hpp"
#include "omok/win_checker.hpp"

namespace omok {

// Threshold-based df-pn (Nagai 2002) proof search for Renju VCT (Victory by Continuous Threats).
//
// Node types (proof numbers are always attacker-centric: pn == 0 means "attacker wins"):
//   OR  node: attacker to move. Children are single fours (free), open threes and "quiet VCF
//             threat" moves (each costs one threat level of the `maxVctDepth` budget). A bounded VCF
//             probe at every free OR node proves plain VCF wins.
//   AND node: defender to move. Children are every defender counter-four plus every free reply that
//             can disturb the attacker's *threat certificate* (an open-four/double-four move, or the
//             proof line of a bounded pass-VCF). A reply is skipped only if re-validating the
//             certificate on the resulting board proves the attacker still wins (exact), or if the
//             reply lies outside the certificate's influence region (lines +-6 around its cells),
//             where it provably cannot change the certificate.
// found == true is returned ONLY for a complete proof; every resource cut-off yields found == false.
class DfpnVctSearcher {
public:
    static constexpr std::size_t kTtBuckets = 1U << 16U;  // x2 slots x 32 B = 4 MB, lazily allocated
    static constexpr std::uint32_t kInf = 100000000U;
    static constexpr int kMaxLevel = 48;
    static constexpr int kMaxChildren = kBoardCells + 4;

    DfpnVctSearcher(VcfSearcher& vcfSearcher, const WinChecker& winChecker,
                    const RenjuRuleChecker& renjuChecker);

    // Advances the transposition-table generation (older entries are replaced first).
    void newTurn() noexcept;

    // df-pn VCT proof search for `attacker` (to move) on `board`; always restores `board`.
    VcfResult search(Board& board, Stone attacker, const std::vector<Move>& hints,
                     const VcfLimits& limits);

private:
    struct TtEntry {
        std::uint64_t key = 0ULL;
        std::uint32_t pn = 1U;
        std::uint32_t dn = 1U;
        std::uint32_t work = 0U;
        std::uint32_t generation = 0U;
        std::int8_t bestR = -1;
        std::int8_t bestC = -1;
        std::uint8_t flags = 0U;
        std::uint8_t pad = 0U;
    };
    struct TtBucket {
        TtEntry slots[2];
    };

    struct PnDn {
        std::uint32_t pn = 1U;
        std::uint32_t dn = 1U;
    };

    struct Child {
        Move move = kInvalidMove;
        std::uint64_t key = 0ULL;
        std::uint32_t pn = 1U;
        std::uint32_t dn = 1U;
        int prio = 0;
        int cost = 0;  // threat levels spent by this move (OR children only)
        int kind = 0;  // OR children: 0 four / forced block, 1 open three, 2 quiet VCF threat
    };

    struct Frame {
        std::array<Child, kMaxChildren> ch{};
        int n = 0;
    };

    // Defender-reply certificate of an AND node (see class comment).
    struct Certificate {
        std::array<Move, 40> wins{};  // open-four / double-four cells for the attacker
        int winCount = 0;
        std::vector<Move> pv;         // pass-VCF proof line (A, D, A, ..., A)
        std::array<std::uint8_t, kBoardCells> region{};
        bool all = false;             // every empty cell must be examined
        Move anchor = kInvalidMove;
    };

    enum class Expand : std::uint8_t { Children, Proven, Disproven };

    void ensureStorage();
    bool checkAbort() noexcept;
    std::uint64_t nodeKey(std::uint64_t boardHash, bool isOr, int rem) const noexcept;
    const TtEntry* probeTt(std::uint64_t key) const noexcept;
    void storeTt(std::uint64_t key, std::uint32_t pn, std::uint32_t dn, std::uint32_t work,
                 Move best, std::uint8_t flags) noexcept;

    PnDn mid(Board& board, bool isOr, Move last, int rem, std::uint32_t thPn, std::uint32_t thDn,
             int level);
    Expand expandOr(Board& board, Move last, int rem, int level, bool probed, Frame& frame,
                    Move& best, std::uint8_t& flags);
    Expand expandAnd(Board& board, Move last, int rem, Frame& frame,
                     std::vector<Move>* certLine = nullptr);

    VcfResult runVcf(Board& board);
    int fiveCells(const Board& board, Move last, Stone stone, std::array<Move, 2>& out) const;
    bool legalFor(const Board& board, Move m, Stone side) const;
    int rawThreeAxes(const Board& board, Move m, Stone side) const;
    // Exact re-validation of a VCF line (A, D, A, ..., A) on the current board. `risky` is raised
    // when the line's legality depends on Renju forbidden-point status (see expandAnd).
    bool replayVcf(Board& board, const std::vector<Move>& pv, bool* risky = nullptr) const;
    bool certificateHolds(Board& board, const Certificate& cert) const;
    void addRegion(Certificate& cert, Move center) const;

    void extractPv(Board& board, bool isOr, Move last, int rem, int level, std::vector<Move>& pv);

    VcfSearcher& vcfSearcher_;
    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;

    std::vector<TtBucket> tt_;
    std::vector<Frame> frames_;
    // Child lists of already expanded nodes (pure function of position + parameters).
    std::unordered_map<std::uint64_t, std::vector<std::uint16_t>> expCache_;
    std::uint32_t generation_ = 1U;

    // Per-search state.
    Stone attacker_ = Stone::Empty;
    Stone defender_ = Stone::Empty;
    bool attFbd_ = false;
    bool defFbd_ = false;
    bool quiet_ = true;
    int subPlies_ = 10;
    std::uint64_t subNodes_ = 1000ULL;
    std::uint64_t paramSalt_ = 0ULL;
    const std::vector<Move>* hints_ = nullptr;
    TimePoint deadline_{};
    std::uint64_t maxNodes_ = 0ULL;
    std::uint64_t nodes_ = 0ULL;
    std::uint32_t ticks_ = 0U;
    Move rootBest_ = kInvalidMove;
    int maxLevelReached_ = 0;
    bool timedOut_ = false;
    bool nodeLimitHit_ = false;
};

}  // namespace omok
