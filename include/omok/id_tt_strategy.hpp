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
#include "omok/renju_rule_checker.hpp"
#include "omok/transposition_table.hpp"
#include "omok/types.hpp"
#include "omok/win_checker.hpp"

namespace omok {

class IterativeDeepeningStrategy : public IMoveStrategy {
public:
    static constexpr int kMaxIterDepth = 16;
    static constexpr int kMaxPly = 32;
    static constexpr int kMaxExtensions = 4;
    static constexpr int kMaxRootMoves = 28;

    IterativeDeepeningStrategy(const WinChecker& winChecker, const RenjuRuleChecker& renjuChecker,
                               std::unique_ptr<ISearchEvaluator> evaluator,
                               std::size_t ttSizeMb = TranspositionTable::kDefaultSizeMb,
                               int maxDepth = kMaxIterDepth);

    std::string_view name() const noexcept override { return "id_tt"; }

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
    };

    RootSearchOutcome searchRoot(Board& board, Stone sideToMove, int depth, int alpha, int beta,
                                 const std::vector<Move>& rootOrder);
    int negamax(Board& board, Stone sideToMove, int depth, int alpha, int beta, int ply,
                int extensions);
    bool checkTimeout() noexcept;
    void recordKiller(int ply, Move m) noexcept;
    void recordHistory(Stone sideToMove, Move m, int depth) noexcept;
    void ageHistory() noexcept;
    bool isLegalMove(const Board& board, Move m, Stone sideToMove) const noexcept;

    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;
    CandidateMoveGenerator moveGenerator_;
    std::unique_ptr<ISearchEvaluator> evaluator_;
    TranspositionTable tt_;
    int maxDepth_ = kMaxIterDepth;

    TimePoint hardDeadline_{};
    TimePoint softDeadline_{};
    bool timeUp_ = false;
    std::uint64_t nodes_ = 0;

    std::array<std::array<Move, 2>, kMaxPly> killers_{};
    std::array<std::array<int, kBoardCells>, 2> history_{};
    std::array<std::array<ScoredMove, kBoardCells>, kMaxPly> moveBuf_{};
    std::array<std::array<Move, kMaxPly>, kMaxPly> pvTable_{};
    std::array<int, kMaxPly> pvLength_{};
};

}  // namespace omok
