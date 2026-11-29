#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "omok/board.hpp"
#include "omok/game_io.hpp"
#include "omok/game_observer.hpp"
#include "omok/move_strategy.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/types.hpp"
#include "omok/win_checker.hpp"

namespace omok {

// GameEngine strictly obeys DIP: it depends only on IMoveStrategy, IGameIO, and IGameObserver
// interfaces and never includes any concrete strategy headers.
class GameEngine {
public:
    GameEngine(RuleConfig ruleConfig, const WinChecker& winChecker,
               const RenjuRuleChecker& renjuChecker, IGameIO& io,
               std::unique_ptr<IMoveStrategy> strategy);

    void addObserver(std::unique_ptr<IGameObserver> observer);

    int run(const BotConfig& config);

    const Board& board() const noexcept { return board_; }

    static bool parseOpeningMoves(std::string_view openingSpec, std::vector<Move>& outMoves,
                                  std::string& errMsg);

private:
    void notifyGameStart(Stone botStone, Stone humanStone);
    void notifyMovePlayed(Move move, Stone stone, const SearchStats* stats);
    void notifyInvalidInput(std::string_view reason);
    void notifyGameOver(std::string_view resultMsg);

    Move ensureLegalBotMove(Move proposed, Stone botStone) const;

    Board board_;
    RuleConfig ruleConfig_{};
    const WinChecker& winChecker_;
    const RenjuRuleChecker& renjuChecker_;
    IGameIO& io_;
    std::unique_ptr<IMoveStrategy> strategy_;
    std::vector<std::unique_ptr<IGameObserver>> observers_;
};

}  // namespace omok
