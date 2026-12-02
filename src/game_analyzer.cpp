#include "omok/game_analyzer.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <string>
#include <system_error>

#include "omok/strategy_factory.hpp"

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
    bool key() {
        skip();
        constexpr std::string_view key = "\"moves\"";
        if (text_.substr(pos_, key.size()) != key) return false;
        pos_ += key.size();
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
}  // namespace

GameAnalyzer::GameAnalyzer(const BotConfig& config)
    : config_(config), win_(config.ruleConfig), renju_(config.ruleConfig),
      tactics_(win_, renju_),
      strategy_(StrategyFactory::create("vcf", EngineDeps{win_, renju_}, config_)) {}

SearchResult GameAnalyzer::search(const Board& board, Stone side, int milliseconds) {
    SearchContext context{};
    context.turnStart = Clock::now();
    context.hardTimeMs = milliseconds;
    context.softTimeMs = milliseconds;
    context.deadline = context.turnStart + std::chrono::milliseconds(milliseconds);
    context.softDeadline = context.deadline;
    context.turnNumber = board.moveCount() + 1;
    context.threads = config_.threads;
    context.maxNodes = config_.maxNodes;
    context.enableBook = false;  // Book scores are not evaluations.
    context.enableVcf = true;
    return strategy_->chooseMove(board, side, context);
}

VcfResult GameAnalyzer::prove(Board& board, Stone attacker, bool* viaVct) {
    if (viaVct) *viaVct = false;
    tactics_.newTurn();
    VcfLimits limits{};
    const auto start = Clock::now();
    limits.maxPlies = VcfSearcher::kMaxVcfPlies;
    limits.maxNodes = 5000000ULL;
    limits.maxVctDepth = VcfSearcher::kMaxVctDepth;
    // Leave most of the proof allowance for multi-step threats, not VCF alone.
    limits.deadline = start + std::chrono::milliseconds(std::max(1, config_.analyzeMs / 5));
    auto proof = tactics_.findWinningVcf(board, attacker, limits);
    if (proof.found) return proof;
    if (viaVct) *viaVct = true;
    limits.deadline = start + std::chrono::milliseconds(config_.analyzeMs);
    return tactics_.findWinningVctInPlace(board, attacker, {}, limits);
}

MoveAnalysis GameAnalyzer::analyze(const Board& position, Stone side, Move played) {
    if (!played.isValid() || !position.isEmpty(played)) {
        throw std::invalid_argument("analysis move is outside the board or occupied");
    }
    MoveAnalysis result{};
    result.ply = position.moveCount();
    result.side = side;
    result.played = played;
    result.book = book_.choose(position, side, renju_) == played;
    Board board = position;
    const auto before = search(board, side, config_.analyzeMs);
    result.best = before.move;
    result.scoreBefore = before.stats.score;
    result.top = before.stats.topMoves;
    result.pv = before.stats.pv;
    if (result.top.empty() && result.best.isValid()) {
        result.top.push_back({result.best, result.scoreBefore});
    }
    const auto winning = prove(board, side);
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
        if (tactics_.hasImmediateWin(board, opp, block) &&
            !tactics_.hasImmediateWin(board, side, ownWin)) {
            bool forcedLoss = renju_.isForbidden(board, block, side);
            if (!forcedLoss) {
                board.makeMove(block, side);
                forcedLoss = tactics_.hasImmediateWin(board, opp, secondWin);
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
        const auto after = search(board, opp, std::max(1, config_.analyzeMs / 4));
        result.scorePlayed = -after.stats.score;
        bool replyViaVct = false;
        const auto reply = prove(board, opp, &replyViaVct);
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
                    const auto stillWinning = prove(afterOpp, side);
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
                    !prove(alternative, opp).found) {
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
    return result;
}

bool parseAnalysisRequest(std::string_view json, std::vector<Move>& moves) {
    moves.clear();
    RequestReader reader(json);
    if (!reader.take('{') || !reader.key() || !reader.take(':') || !reader.take('[')) return false;
    Board validation;
    Stone side = Stone::Black;
    if (!reader.take(']')) {
        do {
            Move move{};
            if (!reader.take('[') || !reader.number(move.r) || !reader.take(',') ||
                !reader.number(move.c) || !reader.take(']') ||
                !move.isValid() || !validation.makeMove(move, side)) return false;
            moves.push_back(move);
            side = opposite(side);
            if (reader.take(']')) break;
            if (!reader.take(',')) return false;
        } while (true);
    }
    return reader.take('}') && reader.finished();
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
        << ",\"book\":" << (a.book ? "true" : "false") << "}\n";
}

int runGameAnalysis(std::istream& in, std::ostream& out, std::ostream& err,
                    const BotConfig& config) {
    std::string line;
    std::vector<Move> moves;
    if (!std::getline(in, line) || !parseAnalysisRequest(line, moves)) {
        err << "ERROR: expected {\"moves\":[[row,col],...]} with distinct board cells\n";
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
            writeMoveAnalysis(out, analyzer.analyze(board, side, move));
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
