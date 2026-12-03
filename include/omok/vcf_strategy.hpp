#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#include "omok/evaluator.hpp"
#include "omok/move_generator.hpp"
#include "omok/move_strategy.hpp"
#include "omok/opening_book.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/time_manager.hpp"
#include "omok/transposition_table.hpp"
#include "omok/types.hpp"
#include "omok/vcf_search.hpp"
#include "omok/win_checker.hpp"

namespace omok {

// v4 Strategy: Attack/Defense VCF (strictly capped <= min(25% turn budget, 400ms))
// + Classical Renju Opening + White Forbidden-Point Trap awareness
// + Lazy SMP Iterative Deepening / 32MB lock-free shared TT / Incremental 4-line Evaluator
// + Shallow VCT Probe / Pass-Threat Gated Root Safety + Post-Verification.
class VcfSearchStrategy : public IMoveStrategy {
public:
    static constexpr int kMaxIterDepth = 16;
    static constexpr int kMaxPly = 32;
    static constexpr int kMaxExtensions = 6;
    static constexpr int kMaxRootMoves = 28;
    static constexpr int kMaxVcfBudgetMs = 400;
    static constexpr int kAttackVcfCapMs = 250;
    static constexpr int kAttackVcfMaxPlies = 20;
    static constexpr int kDefenseVcfMaxPlies = 20;
    static constexpr int kAttackVctCapMs = 95;
    // E3: Pass-threat gated root safety check + reserved post-ID verification budgets.
    static constexpr int kPassThreatVctCapMs = 50;
    static constexpr std::uint64_t kPassThreatVctMaxNodes = 20000ULL;
    static constexpr int kPassThreatVctDepth = 3;
    static constexpr int kRootSafetyBudgetMs = 220;
    static constexpr int kRootSafetyPerMoveMs = 45;
    static constexpr int kRootSafetyMaxVctCandidates = 16;
    static constexpr std::uint64_t kRootSafetyVcfMaxNodes = 12000ULL;
    static constexpr std::uint64_t kRootSafetyVctMaxNodes = 12000ULL;
    static constexpr int kRootSafetyVctDepth = 3;
    static constexpr int kPostVerifyReserveMs = 260;
    static constexpr int kPostVerifyBudgetCapMs = 300;
    static constexpr int kPostVerifyFirstMoveMs = 155;
    static constexpr int kPostVerifyNextMoveMs = 75;
    static constexpr int kPostVerifyMaxCandidates = 8;
    static constexpr std::uint64_t kPostVerifyVcfMaxNodes = 25000ULL;
    static constexpr std::uint64_t kPostVerifyVctMaxNodes = 35000ULL;
    static constexpr int kPostVerifyVctDepth = 3;
    static constexpr int kHardSafetyGuardMs = 15;
    // Decision-time defence (EXP-011): the pass probe only flags the turn; the move about to be
    // played (and its replacements, in rank order) is verified against the opponent's VCF/VCT.
    static constexpr int kDefenseMinDepth = 4;
    static constexpr int kDefensePoolShare = 8;  // Pool = 1/8 of the time left when first used.
    static constexpr int kDefenseCheckShare = 4;  // One check may use at most 1/4 of the pool.
    static constexpr int kDefensePoolCapMs = 150;
    static constexpr int kDefenseMaxReplacements = 12;
    static constexpr std::uint64_t kDefensePoolNodes = 120000ULL;
    static constexpr std::uint64_t kDefenseVcfMaxNodes = 30000ULL;
    static constexpr std::uint64_t kDefenseVctMaxNodes = 35000ULL;
    // Leaf VCF (EXP-011): at depth-0 nodes (either side to move) holding an open three or two
    // closed threes and with no four on board, a tiny capped VCF turns a forced win just beyond
    // the horizon into a mate score.
    static constexpr int kLeafVcfMaxPlies = 6;
    static constexpr std::uint64_t kLeafVcfMaxNodes = 64ULL;

    VcfSearchStrategy(const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker,
                      std::unique_ptr<ISearchEvaluator> evaluator,
                      std::size_t ttSizeMb = TranspositionTable::kDefaultSizeMb,
                      int maxDepth = kMaxIterDepth);
    ~VcfSearchStrategy() override;

    VcfSearchStrategy(const VcfSearchStrategy&) = delete;
    VcfSearchStrategy& operator=(const VcfSearchStrategy&) = delete;
    VcfSearchStrategy(VcfSearchStrategy&&) = delete;
    VcfSearchStrategy& operator=(VcfSearchStrategy&&) = delete;

    std::string_view name() const noexcept override { return "vcf"; }

    SearchResult chooseMove(const Board& board, Stone sideToMove,
                            const SearchContext& ctx) override;
    void startPonder(const Board& board, Stone opponent, Move predictedReply,
                     const SearchContext& ctx) override;
    PonderStats stopPonder(Move actualReply = kInvalidMove) noexcept override;

    const TranspositionTable& transpositionTable() const noexcept { return tt_; }

private:
    friend struct OpenThreeSearchTestAccess;

    enum class OpenThreeMode { Off, Restrict, Mate, Extend, AtMostTwo, PvOnly, NonConsecutive };
    static const OpenThreeMode kOpenThreeMode;

    struct RootSearchOutcome {
        Move bestMove = kInvalidMove;
        int bestScore = 0;
        bool completedFull = false;
        bool firstMoveCompleted = false;
        std::vector<Move> pv;
        std::vector<ScoredMove> scoredMoves;
        // Parallel to scoredMoves: 1 = exact score, 0 = fail-low/fail-high bound only.
        std::vector<std::uint8_t> scoredExact;
    };

    struct OpponentProofResult {
        bool provenLoss = false;
        bool provenWin = false;
        bool endedOnOurTurn = false;
        bool oppStillHasVcfAfterChain = false;
        bool aborted = false;
        bool isVcf = false;
        int proofPlies = 0;
        std::uint64_t nodes = 0;
        std::vector<Move> oppPv;
    };

    struct ProofLossInfo {
        bool proven = false;
        int proofPlies = 0;
        std::uint64_t nodes = 0;
    };

    // Strictly thread-local search state (one owned by main thread, N-1 owned by persistent pool).
    struct SearchWorker {
        int threadId = 0;
        Board board{};
        std::unique_ptr<ISearchEvaluator> evaluator;
        VcfSearcher vcfSearcher;

        TimePoint hardDeadline{};
        std::uint64_t maxNodes = 0ULL;
        bool enableVcf = true;
        RootTrace* rootTrace = nullptr;  // Diagnosis sink (main worker only).

        bool timeUp = false;
        std::uint64_t nodes = 0ULL;
        std::uint64_t nextTimeCheck = 0ULL;
        std::uint64_t reportedNodes = 0ULL;
        std::uint64_t ttProbes = 0ULL;
        std::uint64_t ttHits = 0ULL;

        std::array<std::array<Move, 2>, kMaxPly> killers{};
        std::array<std::array<int, kBoardCells>, 2> history{};
        std::array<std::array<Move, kBoardCells>, 2> countermoves{};
        std::array<std::array<ScoredMove, kBoardCells>, kMaxPly> moveBuf{};
        std::array<std::array<Move, kMaxPly>, kMaxPly> pvTable{};
        std::array<int, kMaxPly> pvLength{};

        // Completed iterative-deepening outcome for thread voting.
        Move bestMove = kInvalidMove;
        int bestScore = 0;
        int completedDepth = 0;
        std::vector<Move> bestPv;
        std::vector<ScoredMove> topMoves;
        bool hasResult = false;

        SearchWorker(int id, const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker,
                     std::unique_ptr<ISearchEvaluator> eval);

        void prepareNewTurn() noexcept;
        void ageHistory() noexcept;
        void recordKiller(int ply, Move m) noexcept;
        void recordHistory(Stone sideToMove, Move m, int depth) noexcept;
        void penalizeHistory(Stone sideToMove, Move m, int depth) noexcept;
    };

    // Immutable per-turn job snapshot published by main thread before waking helpers.
    struct SmpJob {
        Board rootBoard{};
        Stone sideToMove = Stone::Empty;
        std::vector<Move> rootOrder;
        int maxDepth = kMaxIterDepth;
        TimePoint hardDeadline{};
        std::uint64_t maxNodes = 0ULL;
        bool enableVcf = true;
    };

    Move chooseOpeningMove(const Board& board, Stone sideToMove) const noexcept;
    OpponentProofResult proveOpponentWinAfterMove(Board& board, Stone sideToMove, Move m,
                                                  bool checkVcf, bool checkVct, int vcfMaxPlies,
                                                  std::uint64_t vcfMaxNodes, int vctMaxPlies,
                                                  int vctMaxDepth, std::uint64_t vctMaxNodes,
                                                  TimePoint deadline,
                                                  const std::vector<Move>& oppHints,
                                                  bool checkPassVcfOnOurTurn = false);
    RootSearchOutcome searchRoot(SearchWorker& w, Stone sideToMove, int depth, int alpha, int beta,
                                 const std::vector<Move>& rootOrder);
    int negamax(SearchWorker& w, Stone sideToMove, int depth, int alpha, int beta, int ply,
                int extensions, bool allowNull = true, bool previousOpenThreeExtension = false);
    int qsearch(SearchWorker& w, Stone sideToMove, int alpha, int beta, int ply, int qDepth);
    bool leafVcf(SearchWorker& w, Stone sideToMove, int ply, int& outScore);
    bool checkTimeout(SearchWorker& w) noexcept;
    bool isLegalMove(const Board& board, Move m, Stone sideToMove) const noexcept;
    // Returns the reply count, or a negative sentinel for no threat / timeout.
    int restrictOpenThreeReplies(Board& board, Stone defender,
                                 std::array<ScoredMove, kBoardCells>& moves, int count,
                                 TimePoint deadline) const;

    // Persistent Lazy SMP thread pool lifecycle and helpers.
    void ensureThreadPool(int desiredThreads);
    void shutdownThreadPool() noexcept;
    void helperThreadLoop(std::size_t helperIdx);
    void runHelperSearch(SearchWorker& w);
    void startHelperBatch();
    void stopAndWaitHelpers() noexcept;

    static std::vector<Move> diversifyRootOrder(const std::vector<Move>& baseOrder, int threadId,
                                                std::uint64_t boardHash);
    static bool shouldHelperSkipDepth(int threadId, int depth, int maxDepth) noexcept;

    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;
    CandidateMoveGenerator moveGenerator_;
    OpeningBook openingBook_;
    TranspositionTable tt_;
    TimeManager timeManager_{};
    int maxDepth_ = kMaxIterDepth;

    SearchWorker mainWorker_;

    // Exclusively owns mainWorker_ while the main thread is blocked in input.
    std::thread ponderThread_;
    Move ponderPrediction_ = kInvalidMove;
    bool ponderAdvancedGeneration_ = false;

    // Lazy SMP shared coordination (no mutable search state shared other than lock-free TT).
    std::atomic<bool> stopSearch_{false};
    std::atomic<std::uint64_t> sharedNodes_{0ULL};
    int activeThreads_ = 1;

    SmpJob smpJob_{};
    std::mutex poolMutex_;
    std::condition_variable poolWakeCv_;
    std::condition_variable poolDoneCv_;
    std::vector<std::unique_ptr<SearchWorker>> helperWorkers_;
    std::vector<std::thread> helperThreads_;
    std::uint64_t jobGeneration_ = 0ULL;
    int pendingHelpers_ = 0;
    bool poolShutdown_ = false;
    int poolHelperCount_ = 0;
};

}  // namespace omok
