#pragma once

#include <iosfwd>
#include <string_view>
#include <vector>

#include "omok/board.hpp"
#include "omok/move_strategy.hpp"
#include "omok/opening_book.hpp"
#include "omok/move_features.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/vcf_search.hpp"
#include "omok/win_checker.hpp"

namespace omok {

// One diagnosed move: the played move, the raw search choice, or a caller probe.
struct MoveReport {
    Move move{};
    bool played = false;
    bool rawBest = false;
    bool probed = false;
    // not_generated | cut_cap | filtered | unsearched | shallow | full | shortcut (search ended
    // before iterative deepening) | occupied. "full" = scored at the completed depth (exact or
    // a fail-low bound, see exactDepth); "shallow" = only scored at older depths.
    std::string_view status = "not_generated";
    int genIndex = -1;       // Index in the generator output, -1 when absent.
    int rank = -1;           // 1-based among fully searched root moves, -1 otherwise.
    int score = 0;           // Last root score (exact when depth == exactDepth).
    int depth = 0;           // Deepest iteration that scored the move.
    int exactDepth = 0;      // Deepest iteration with an in-window score.
    int reSearches = 0;
    MoveFeatures features{};
};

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
    // Raw search choice before any proof promotion or safe-alternative substitution.
    Move rawBest{};
    int rawBestScore = 0;
    int searchDepth = 0;             // Completed iterative-deepening depth of the root search.
    int multiPvRequested = 0;
    int scoredFull = 0;              // Root moves scored to the completed depth.
    int scoredAny = 0;               // Root moves scored at any depth.
    int generatedCount = 0;          // Generator output size before the root cap.
    int rootMoveCount = 0;           // Moves handed to iterative deepening.
    std::string shortcut;            // Search ended before iterative deepening ("" = no).
    std::vector<MoveReport> reports;
};

class GameAnalyzer {
public:
    explicit GameAnalyzer(const BotConfig& config);
    MoveAnalysis analyze(const Board& position, Stone side, Move played,
                         const std::vector<Move>& probes = {});

private:
    // With --nodes N the analysis is reproducible: one thread, node caps, no wall clock.
    bool deterministic() const noexcept { return config_.maxNodes > 0ULL; }
    SearchResult search(IMoveStrategy& strategy, const Board& board, Stone side, int milliseconds,
                        RootTrace* trace = nullptr, int nodeDivisor = 1);
    VcfResult prove(VcfSearcher& tactics, Board& board, Stone attacker, bool* viaVct = nullptr);

    BotConfig config_;
    WinChecker win_;
    RenjuRuleChecker renju_;
    OpeningBook book_;
};

// Accepts {"moves":[[r,c],...]} with an optional "probe":[[r,c],...] in either key order.
// Probe cells are diagnosed at every analyzed ply; occupied ones are reported as such.
// A final [-1,-1] timeout marker is not included in moves or ply numbering.
bool parseAnalysisRequest(std::string_view json, std::vector<Move>& moves,
                          std::vector<Move>* probes = nullptr);
void writeMoveAnalysis(std::ostream& out, const MoveAnalysis& analysis);
int runGameAnalysis(std::istream& in, std::ostream& out, std::ostream& err,
                    const BotConfig& config);

}  // namespace omok
