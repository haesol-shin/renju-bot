#include "omok/game_analyzer.hpp"

#include <algorithm>
#include <charconv>
#include <array>
#include <chrono>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <string>
#include <system_error>

#include "omok/strategy_factory.hpp"
#include "omok/vcf_strategy.hpp"

namespace omok {
namespace {
constexpr int kMate = 1000000;
constexpr int kMateThreshold = 999000;

class RequestReader {
public:
    explicit RequestReader(std::string_view text) : text_(text) {}
    bool take(char expected) {
        skip();
        if (pos_ == text_.size() || text_[pos_] != expected) return false;
        ++pos_;
        return true;
    }
    bool key(std::string_view name) {
        skip();
        if (pos_ == text_.size() || text_[pos_] != '"') return false;
        if (text_.substr(pos_ + 1, name.size()) != name) return false;
        if (pos_ + 1 + name.size() >= text_.size() || text_[pos_ + 1 + name.size()] != '"') return false;
        pos_ += name.size() + 2;
        return true;
    }
    bool number(int& value) {
        skip();
        const char* begin = text_.data() + pos_;
        const char* end = text_.data() + text_.size();
        const auto [ptr, ec] = std::from_chars(begin, end, value);
        if (ec != std::errc{} || ptr == begin) return false;
        pos_ += static_cast<std::size_t>(ptr - begin);
        return true;
    }
    bool finished() {
        skip();
        return pos_ == text_.size();
    }
private:
    void skip() {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' ||
               text_[pos_] == '\r' || text_[pos_] == '\n')) ++pos_;
    }
    std::string_view text_;
    std::size_t pos_ = 0;
};

void writeMove(std::ostream& out, Move move) {
    out << '[' << move.r << ',' << move.c << ']';
}

int mateScore(const VcfResult& proof) {
    return kMate - std::max(1, static_cast<int>(proof.pv.size()));
}

void writeThreats(std::ostream& out, const ThreatCounts& t) {
    out << "{\"five\":" << t.five << ",\"flex4\":" << t.flex4 << ",\"block4\":" << t.block4
        << ",\"flex3\":" << t.flex3 << ",\"block3\":" << t.block3 << ",\"flex2\":" << t.flex2
        << ",\"overline\":" << t.overline << '}';
}

void writeThreatDirs(std::ostream& out, const std::array<ThreatCounts, 4>& dirs) {
    out << '[';
    for (std::size_t d = 0; d < dirs.size(); ++d) {
        if (d != 0) out << ',';
        writeThreats(out, dirs[d]);
    }
    out << ']';
}

void writeFeatures(std::ostream& out, const MoveFeatures& f) {
    if (!f.valid) {
        out << "null";
        return;
    }
    out << "{\"own\":";
    writeThreats(out, f.ownTotal);
    out << ",\"own_dir\":";
    writeThreatDirs(out, f.own);
    out << ",\"removed\":";
    writeThreats(out, f.removedTotal);
    out << ",\"removed_dir\":";
    writeThreatDirs(out, f.removed);
    out << ",\"four_three\":" << (f.fourThree ? "true" : "false")
        << ",\"three_three\":" << (f.threeThree ? "true" : "false")
        << ",\"four_four\":" << (f.fourFour ? "true" : "false")
        << ",\"forbidden\":\"" << toString(f.forbidden) << '"'
        << ",\"opp_forbidden_here\":" << (f.opponentForbiddenHere ? "true" : "false")
        << ",\"dist_last1\":" << f.distLast1 << ",\"dist_last2\":" << f.distLast2 << '}';
}

void writeDiagnosis(std::ostream& out, const MoveAnalysis& a) {
    out << ",\"multipv\":{\"requested\":" << a.multiPvRequested
        << ",\"returned\":" << a.top.size() << ",\"scored\":" << a.scoredFull
        << ",\"scored_any\":" << a.scoredAny << "},\"raw_best\":";
    writeMove(out, a.rawBest);
    out << ",\"raw_best_score\":" << a.rawBestScore << ",\"search_depth\":" << a.searchDepth
        << ",\"search\":{\"shortcut\":\"" << a.shortcut << "\",\"generated\":" << a.generatedCount
        << ",\"root_cap\":" << VcfSearchStrategy::kMaxRootMoves
        << ",\"root_moves\":" << a.rootMoveCount << "},\"moves\":[";
    bool first = true;
    for (const auto& r : a.reports) {
        if (!first) out << ',';
        first = false;
        out << "{\"move\":";
        writeMove(out, r.move);
        out << ",\"roles\":[";
        bool firstRole = true;
        const auto role = [&](bool on, const char* name) {
            if (!on) return;
            if (!firstRole) out << ',';
            firstRole = false;
            out << '"' << name << '"';
        };
        role(r.played, "played");
        role(r.rawBest, "raw_best");
        role(r.probed, "probe");
        out << "],\"status\":\"" << r.status << "\",\"gen_index\":" << r.genIndex
            << ",\"rank\":" << r.rank << ",\"score\":" << r.score << ",\"depth\":" << r.depth
            << ",\"exact_depth\":" << r.exactDepth << ",\"re_searches\":" << r.reSearches
            << ",\"features\":";
        writeFeatures(out, r.features);
        out << '}';
    }
    out << ']';
}

// Summarizes how the root search treated each diagnosed move. Reads the trace only.
void fillReports(MoveAnalysis& result, const RootTrace& trace, const Board& position,
                 const RenjuRuleChecker& rules, Stone side, Move played,
                 const std::vector<Move>& probes, int multiPv) {
    result.multiPvRequested = multiPv;
    result.shortcut = trace.shortcut;
    result.generatedCount = static_cast<int>(trace.generated.size());
    result.rootMoveCount = static_cast<int>(trace.rootOrder.size());
    result.scoredAny = static_cast<int>(trace.entries.size());
    const int completed = trace.completedDepth;
    std::vector<const RootTrace::Entry*> full;
    for (const auto& e : trace.entries) {
        if (e.depth >= completed) full.push_back(&e);
    }
    std::stable_sort(full.begin(), full.end(), [](const auto* a, const auto* b) {
        return a->score > b->score;
    });
    result.scoredFull = static_cast<int>(full.size());

    const auto add = [&](Move m, bool isPlayed, bool isRaw, bool isProbe) {
        if (!m.isValid()) return;
        for (auto& existing : result.reports) {
            if (existing.move == m) {
                existing.played = existing.played || isPlayed;
                existing.rawBest = existing.rawBest || isRaw;
                existing.probed = existing.probed || isProbe;
                return;
            }
        }
        MoveReport r{};
        r.move = m;
        r.played = isPlayed;
        r.rawBest = isRaw;
        r.probed = isProbe;
        r.features = describeMove(position, rules, side, m);
        const auto gen = std::find(trace.generated.begin(), trace.generated.end(), m);
        if (gen != trace.generated.end()) r.genIndex = static_cast<int>(gen - trace.generated.begin());
        const bool inRoot = std::find(trace.rootOrder.begin(), trace.rootOrder.end(), m) !=
                            trace.rootOrder.end();
        const RootTrace::Entry* entry = nullptr;
        for (const auto& e : trace.entries) {
            if (e.move == m) { entry = &e; break; }
        }
        if (entry) {
            r.score = entry->score;
            r.depth = entry->depth;
            r.exactDepth = entry->exactDepth;
            r.reSearches = entry->reSearches;
        }
        if (!position.isEmpty(m)) {
            r.status = "occupied";
        } else if (!trace.shortcut.empty()) {
            r.status = "shortcut";
        } else if (!inRoot) {
            if (r.genIndex < 0) r.status = "not_generated";
            else if (r.genIndex >= VcfSearchStrategy::kMaxRootMoves) r.status = "cut_cap";
            else r.status = "filtered";
        } else if (!entry) {
            r.status = "unsearched";
        } else if (entry->depth >= completed) {
            r.status = "full";
            const auto at = std::find(full.begin(), full.end(), entry);
            r.rank = static_cast<int>(at - full.begin()) + 1;
            r.score = entry->score;
        } else {
            r.status = "shallow";
        }
        result.reports.push_back(r);
    };
    add(played, true, false, false);
    add(result.rawBest, false, true, false);
    for (const Move m : probes) add(m, false, false, true);
}
}  // namespace

GameAnalyzer::GameAnalyzer(const BotConfig& config)
    : config_(config), win_(config.ruleConfig), renju_(config.ruleConfig) {}

SearchResult GameAnalyzer::search(IMoveStrategy& strategy, const Board& board, Stone side,
                                  int milliseconds, RootTrace* trace, int nodeDivisor) {
    SearchContext context{};
    context.turnStart = Clock::now();
    context.hardTimeMs = milliseconds;
    context.softTimeMs = milliseconds;
    context.deadline = context.turnStart + std::chrono::milliseconds(milliseconds);
    context.softDeadline = context.deadline;
    context.turnNumber = board.moveCount() + 1;
    context.threads = config_.threads;
    context.maxNodes = config_.maxNodes;
    if (deterministic()) {
        // A node budget replaces the wall clock; one thread keeps the tree reproducible.
        context.useTimeLimit = false;
        context.threads = 1;
        context.maxNodes = std::max<std::uint64_t>(1ULL, config_.maxNodes / nodeDivisor);
    }
    context.enableBook = false;  // Book scores are not evaluations.
    context.enableVcf = true;
    context.rootTrace = trace;
    return strategy.chooseMove(board, side, context);
}

VcfResult GameAnalyzer::prove(VcfSearcher& tactics, Board& board, Stone attacker, bool* viaVct) {
    if (viaVct) *viaVct = false;
    tactics.newTurn();
    VcfLimits limits{};
    const auto start = Clock::now();
    limits.maxPlies = VcfSearcher::kMaxVcfPlies;
    limits.maxNodes = 5000000ULL;
    limits.maxVctDepth = VcfSearcher::kMaxVctDepth;
    if (deterministic()) {
        // No deadline: the node caps below bound both proofs (VCT gets the larger share).
        limits.deadline = TimePoint{};
        limits.maxNodes = std::max<std::uint64_t>(1ULL, config_.maxNodes / 5);
        auto proof = tactics.findWinningVcf(board, attacker, limits);
        if (proof.found) return proof;
        if (viaVct) *viaVct = true;
        limits.maxNodes = config_.maxNodes;
        return tactics.findWinningVctInPlace(board, attacker, {}, limits);
    }
    // Leave most of the proof allowance for multi-step threats, not VCF alone.
    limits.deadline = start + std::chrono::milliseconds(std::max(1, config_.analyzeMs / 5));
    auto proof = tactics.findWinningVcf(board, attacker, limits);
    if (proof.found) return proof;
    if (viaVct) *viaVct = true;
    limits.deadline = start + std::chrono::milliseconds(config_.analyzeMs);
    return tactics.findWinningVctInPlace(board, attacker, {}, limits);
}

MoveAnalysis GameAnalyzer::analyze(const Board& position, Stone side, Move played,
                                   const std::vector<Move>& probes) {
    if (!played.isValid() || !position.isEmpty(played)) {
        throw std::invalid_argument("analysis move is outside the board or occupied");
    }
    MoveAnalysis result{};
    result.ply = position.moveCount();
    result.side = side;
    result.played = played;
    result.book = book_.choose(position, side, renju_) == played;
    Board board = position;
    RootTrace trace;
    // Keep the same order and allowances within a ply, without warming the next ply.
    auto strategy = StrategyFactory::create("vcf", EngineDeps{win_, renju_}, config_);
    VcfSearcher tactics(win_, renju_);
    const auto before = search(*strategy, board, side, config_.analyzeMs, &trace);
    result.rawBest = before.move;
    result.rawBestScore = before.stats.score;
    result.searchDepth = before.stats.depth;
    result.best = before.move;
    result.scoreBefore = before.stats.score;
    result.top = before.stats.topMoves;
    result.pv = before.stats.pv;
    if (result.top.empty() && result.best.isValid()) {
        result.top.push_back({result.best, result.scoreBefore});
    }
    const auto winning = prove(tactics, board, side);
    if (winning.found) {
        result.forced = "win";
        result.forcedLen = std::max(1, static_cast<int>(winning.pv.size()));
        result.best = winning.firstMove;
        result.pv = winning.pv;
        result.scoreBefore = mateScore(winning);
        const auto found = std::find_if(result.top.begin(), result.top.end(),
            [&](const ScoredMove& entry) { return entry.move == result.best; });
        if (found != result.top.end()) result.top.erase(found);
        result.top.insert(result.top.begin(), {result.best, result.scoreBefore});
    } else {
        // A mate score from a selective search is not a proof for every legal move.
        // An immediate threat is different: without our own win, its square is
        // the only possible defense. If even that defense fails, the loss is proved.
        const Stone opp = opposite(side);
        Move block, ownWin, secondWin;
        if (tactics.hasImmediateWin(board, opp, block) &&
            !tactics.hasImmediateWin(board, side, ownWin)) {
            bool forcedLoss = renju_.isForbidden(board, block, side);
            if (!forcedLoss) {
                board.makeMove(block, side);
                forcedLoss = tactics.hasImmediateWin(board, opp, secondWin);
                board.unmakeMove();
            }
            if (forcedLoss) {
                result.forced = "loss";
                result.forcedLen = 2;
                result.scoreBefore = -kMate + result.forcedLen;
            }
        }
    }
    if (result.top.size() > static_cast<std::size_t>(config_.multiPv)) {
        result.top.resize(static_cast<std::size_t>(config_.multiPv));
    }

    const bool forbidden = renju_.isForbidden(board, played, side);
    board.makeMove(played, side);
    if (forbidden) {
        result.forbidden = true;
        result.scorePlayed = -kMate + 1;
        result.playedAllowsForcedLoss = true;
    } else if (win_.checkWin(board, played, side)) {
        result.scorePlayed = kMate - 1;
    } else if (board.isFull()) {
        result.scorePlayed = 0;
    } else {
        const Stone opp = opposite(side);
        const auto after = search(*strategy, board, opp, std::max(1, config_.analyzeMs / 4), nullptr, 4);
        result.scorePlayed = -after.stats.score;
        bool replyViaVct = false;
        const auto reply = prove(tactics, board, opp, &replyViaVct);
        result.playedAllowsForcedLoss = reply.found;
        if (reply.found) {
            result.replyKind = replyViaVct ? "vct" : "vcf";
            result.replyLen = std::max(1, static_cast<int>(reply.pv.size()));
        }
        if (winning.found && played != winning.firstMove) {
            if (reply.found) {
                result.playedMissedForcedWin = true;
            } else if (result.scorePlayed >= kMateThreshold) {
                result.playedMissedForcedWin = false;
            } else if (after.move.isValid() && board.isEmpty(after.move) &&
                       !renju_.isForbidden(board, after.move, opp)) {
                // Check whether side's forced win still holds after opponent's best reply.
                Board afterOpp = board;
                afterOpp.makeMove(after.move, opp);
                if (win_.checkWin(afterOpp, after.move, opp)) {
                    result.playedMissedForcedWin = true;
                } else {
                    const auto stillWinning = prove(tactics, afterOpp, side);
                    result.playedMissedForcedWin = !stillWinning.found;
                    if (stillWinning.found) {
                        result.scorePlayed = std::max(result.scorePlayed, mateScore(stillWinning));
                    }
                }
            } else {
                result.playedMissedForcedWin = false;
            }
        }
        // Look for an unrefuted alternative. The search shortlist is not exhaustive.
        if (reply.found && !winning.found && result.forced != "loss") {
            Move safeAlternative = kInvalidMove;
            int safeAlternativeScore = result.scoreBefore;
            std::vector<Move> refutedCandidates;
            refutedCandidates.push_back(played);
            for (const auto& candidate : before.stats.topMoves) {
                const Move m = candidate.move;
                if (m == played || !m.isValid() || !position.isEmpty(m) ||
                    renju_.isForbidden(position, m, side)) {
                    continue;
                }
                Board alternative = position;
                alternative.makeMove(m, side);
                if (win_.checkWin(alternative, m, side) ||
                    !prove(tactics, alternative, opp).found) {
                    safeAlternative = m;
                    safeAlternativeScore = candidate.score;
                    break;
                }
                refutedCandidates.push_back(m);
            }
            if (safeAlternative.isValid()) {
                if (result.best != safeAlternative) {
                    result.best = safeAlternative;
                    result.pv.assign(1, safeAlternative);
                }
                result.scoreBefore = safeAlternativeScore;
                const int refutedScore = -kMate + 2;
                for (auto& entry : result.top) {
                    if (std::find(refutedCandidates.begin(), refutedCandidates.end(), entry.move) !=
                        refutedCandidates.end()) {
                        entry.score = std::min(entry.score, refutedScore);
                    }
                }
                const auto found = std::find_if(result.top.begin(), result.top.end(),
                    [&](const ScoredMove& entry) { return entry.move == result.best; });
                if (found != result.top.end()) {
                    result.top.erase(found);
                }
                std::stable_sort(result.top.begin(), result.top.end(),
                    [](const ScoredMove& a, const ScoredMove& b) { return a.score > b.score; });
                result.top.insert(result.top.begin(), {result.best, safeAlternativeScore});
                if (result.top.size() > static_cast<std::size_t>(config_.multiPv)) {
                    result.top.resize(static_cast<std::size_t>(config_.multiPv));
                }
            } else {
                result.forced = "no_alternative";
            }
        }
    }
    // Playing the engine's best move loses nothing by definition; the separate post-move
    // search would otherwise inject side-to-move parity noise into the review's EP loss.
    if (!forbidden && played == result.best) {
        result.scorePlayed = result.scoreBefore;
    }
    if (forbidden && winning.found && played != winning.firstMove) {
        result.playedMissedForcedWin = true;
    }
    fillReports(result, trace, position, renju_, side, played, probes, config_.multiPv);
    return result;
}

bool parseAnalysisRequest(std::string_view json, std::vector<Move>& moves,
                          std::vector<Move>* probes) {
    moves.clear();
    if (probes) probes->clear();
    RequestReader reader(json);
    auto list = [&reader](std::vector<Move>& out, bool sequential) {
        if (!reader.take(':') || !reader.take('[')) return false;
        Board validation;
        Stone side = Stone::Black;
        if (reader.take(']')) return true;
        do {
            Move move{};
            if (!reader.take('[') || !reader.number(move.r) || !reader.take(',') ||
                !reader.number(move.c) || !reader.take(']')) return false;
            if (sequential && move == Move{-1, -1}) return reader.take(']');
            if (!move.isValid()) return false;
            if (sequential) {
                if (!validation.makeMove(move, side)) return false;
                side = opposite(side);
            } else if (std::find(out.begin(), out.end(), move) != out.end()) {
                return false;
            }
            out.push_back(move);
            if (reader.take(']')) return true;
            if (!reader.take(',')) return false;
        } while (true);
    };
    if (!reader.take('{')) return false;
    bool haveMoves = false;
    bool haveProbe = false;
    std::vector<Move> ignoredProbes;
    std::vector<Move>& probeOut = probes ? *probes : ignoredProbes;
    do {
        if (!haveMoves && reader.key("moves")) {
            if (!list(moves, true)) return false;
            haveMoves = true;
        } else if (!haveProbe && reader.key("probe")) {
            if (!list(probeOut, false)) return false;
            haveProbe = true;
        } else {
            return false;
        }
    } while (reader.take(','));
    return haveMoves && reader.take('}') && reader.finished();
}

void writeMoveAnalysis(std::ostream& out, const MoveAnalysis& a) {
    out << "{\"ply\":" << a.ply << ",\"side\":\"" << (a.side == Stone::Black ? 'B' : 'W')
        << "\",\"played\":";
    writeMove(out, a.played);
    out << ",\"best\":";
    writeMove(out, a.best);
    out << ",\"top\":[";
    bool first = true;
    for (const auto& entry : a.top) {
        if (!first) out << ',';
        first = false;
        out << "{\"move\":";
        writeMove(out, entry.move);
        out << ",\"score\":" << entry.score << '}';
    }
    out << "],\"pv\":[";
    first = true;
    for (const Move m : a.pv) {
        if (!first) out << ',';
        first = false;
        writeMove(out, m);
    }
    out << "],\"score_before\":" << a.scoreBefore << ",\"score_played\":" << a.scorePlayed
        << ",\"forced\":\"" << a.forced << "\",\"forced_len\":" << a.forcedLen
        << ",\"played_allows_forced_loss\":" << (a.playedAllowsForcedLoss ? "true" : "false")
        << ",\"reply_kind\":\"" << a.replyKind << "\",\"reply_len\":" << a.replyLen
        << ",\"played_missed_forced_win\":" << (a.playedMissedForcedWin ? "true" : "false")
        << ",\"forbidden\":" << (a.forbidden ? "true" : "false")
        << ",\"book\":" << (a.book ? "true" : "false");
    writeDiagnosis(out, a);
    out << "}\n";
}

int runGameAnalysis(std::istream& in, std::ostream& out, std::ostream& err,
                    const BotConfig& config) {
    std::string line;
    std::vector<Move> moves;
    std::vector<Move> probes;
    if (!std::getline(in, line) || !parseAnalysisRequest(line, moves, &probes)) {
        err << "ERROR: expected {\"moves\":[[row,col],...],\"probe\":[[row,col],...]?} "
               "with distinct board cells\n";
        return 1;
    }
    GameAnalyzer analyzer(config);
    Board board;
    Stone side = Stone::Black;
    std::size_t ply = 0;
    for (const Move move : moves) {
        const bool sideSelected =
            config.analyzeSide == AnalyzeSide::Both ||
            (config.analyzeSide == AnalyzeSide::Black) == (side == Stone::Black);
        if (ply >= static_cast<std::size_t>(config.analyzeFrom) && sideSelected) {
            writeMoveAnalysis(out, analyzer.analyze(board, side, move, probes));
            out.flush();
        }
        ++ply;
        board.makeMove(move, side);
        side = opposite(side);
    }
    out << "{\"done\":true}\n";
    return 0;
}

}  // namespace omok
