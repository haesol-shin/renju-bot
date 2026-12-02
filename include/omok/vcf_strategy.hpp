#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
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
// + Iterative Deepening / 32MB pre-touch TT / Incremental 4-line Evaluator / Shallow VCT Probe.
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
    // Leaf VCF (EXP-011): at depth-0 nodes (either side to move) holding an open three or two
    // closed threes and with no four on board, a tiny capped VCF turns a forced win just beyond
    // the horizon into a mate score.
    static constexpr int kLeafVcfMaxPlies = 6;
    static constexpr std::uint64_t kLeafVcfMaxNodes = 64ULL;

    VcfSearchStrategy(const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker,
                      std::unique_ptr<ISearchEvaluator> evaluator,
                      std::size_t ttSizeMb = TranspositionTable::kDefaultSizeMb,
                      int maxDepth = kMaxIterDepth);

    std::string_view name() const noexcept override { return "vcf"; }

    SearchResult chooseMove(const Board& board, Stone sideToMove,
                            const SearchContext& ctx) override;

    const TranspositionTable& transpositionTable() const noexcept { return tt_; }

private:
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

    Move chooseOpeningMove(const Board& board, Stone sideToMove) const noexcept;
    RootSearchOutcome searchRoot(Board& board, Stone sideToMove, int depth, int alpha, int beta,
                                 const std::vector<Move>& rootOrder);
    int negamax(Board& board, Stone sideToMove, int depth, int alpha, int beta, int ply,
                int extensions, bool allowNull = true);
    int qsearch(Board& board, Stone sideToMove, int alpha, int beta, int ply, int qDepth);
    bool leafVcf(Board& board, Stone sideToMove, int ply, int& outScore);
    bool checkTimeout() noexcept;
    void recordKiller(int ply, Move m) noexcept;
    void recordHistory(Stone sideToMove, Move m, int depth) noexcept;
    void penalizeHistory(Stone sideToMove, Move m, int depth) noexcept;
    void ageHistory() noexcept;
    bool isLegalMove(const Board& board, Move m, Stone sideToMove) const noexcept;

    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;
    CandidateMoveGenerator moveGenerator_;
    VcfSearcher vcfSearcher_;
    OpeningBook openingBook_;
    std::unique_ptr<ISearchEvaluator> evaluator_;
    TranspositionTable tt_;
    TimeManager timeManager_{};
    int maxDepth_ = kMaxIterDepth;

    TimePoint hardDeadline_{};
    TimePoint softDeadline_{};
    std::uint64_t maxNodes_ = 0ULL;
    bool timeUp_ = false;
    std::uint64_t nextTimeCheck_ = 0;
    bool enableVcf_ = true;
    std::uint64_t nodes_ = 0;

    std::array<std::array<Move, 2>, kMaxPly> killers_{};
    std::array<std::array<int, kBoardCells>, 2> history_{};
    std::array<std::array<Move, kBoardCells>, 2> countermoves_{};
    std::array<std::array<ScoredMove, kBoardCells>, kMaxPly> moveBuf_{};
    std::array<std::array<Move, kMaxPly>, kMaxPly> pvTable_{};
    std::array<int, kMaxPly> pvLength_{};
};

}  // namespace omok
