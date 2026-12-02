#pragma once

#include <iosfwd>
#include <memory>
#include <string_view>
#include <vector>

#include "omok/board.hpp"
#include "omok/move_strategy.hpp"
#include "omok/opening_book.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/vcf_search.hpp"
#include "omok/win_checker.hpp"

namespace omok {

struct MoveAnalysis {
    int ply = 0;  // Zero-based index into the input moves.
    Stone side = Stone::Black;
    Move played{};
    Move best{};
    std::vector<ScoredMove> top;
    std::vector<Move> pv;
    int scoreBefore = 0;
    int scorePlayed = 0;
    std::string_view forced = "none";
    int forcedLen = 0;
    bool playedAllowsForcedLoss = false;
    std::string_view replyKind = "none";  // "vcf" or "vct" when the opponent proof was found.
    int replyLen = 0;                      // Length of that proof in plies.
    bool playedMissedForcedWin = false;
    bool forbidden = false;
    bool book = false;
};

class GameAnalyzer {
public:
    explicit GameAnalyzer(const BotConfig& config);
    MoveAnalysis analyze(const Board& position, Stone side, Move played);

private:
    SearchResult search(const Board& board, Stone side, int milliseconds);
    VcfResult prove(Board& board, Stone attacker, bool* viaVct = nullptr);

    BotConfig config_;
    WinChecker win_;
    RenjuRuleChecker renju_;
    VcfSearcher tactics_;
    OpeningBook book_;
    std::unique_ptr<IMoveStrategy> strategy_;
};

bool parseAnalysisRequest(std::string_view json, std::vector<Move>& moves);
void writeMoveAnalysis(std::ostream& out, const MoveAnalysis& analysis);
int runGameAnalysis(std::istream& in, std::ostream& out, std::ostream& err,
                    const BotConfig& config);

}  // namespace omok
