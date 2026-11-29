#include "omok/game_observer.hpp"

#include <cmath>
#include <iomanip>
#include <sstream>

namespace omok {

void StderrMetricsObserver::onGameStart(Stone /*botStone*/, Stone /*humanStone*/) {}

void StderrMetricsObserver::onInvalidInput(std::string_view /*reason*/) {}

void StderrMetricsObserver::onGameOver(const Board& /*board*/, std::string_view /*resultMsg*/) {}

std::string StderrMetricsObserver::formatMetricsJson(Move move, Stone stone,
                                                     const SearchStats& stats) {
    std::ostringstream oss;

    const int safeTimeMs = stats.timeMs > 0 ? stats.timeMs : 0;
    const std::uint64_t safeNps =
        (safeTimeMs <= 0)
            ? stats.nodes
            : ((stats.nps > 0) ? stats.nps
                               : (stats.nodes * 1000ULL) / static_cast<std::uint64_t>(safeTimeMs));

    const double safeHitRate = std::isfinite(stats.ttHitRate) ? stats.ttHitRate : 0.0;

    oss << "{\"type\":\"search_metrics\""
        << ",\"turn\":" << stats.turn
        << ",\"color\":\"" << toString(stone) << "\""
        << ",\"move\":[" << move.r << "," << move.c << "]"
        << ",\"time_ms\":" << safeTimeMs
        << ",\"depth\":" << stats.depth
        << ",\"nodes\":" << stats.nodes
        << ",\"nps\":" << safeNps
        << ",\"candidates\":" << stats.candidates
        << ",\"score\":" << stats.score
        << ",\"vcf\":" << (stats.vcf ? "true" : "false")
        << ",\"tt_hit_rate\":";

    if (safeHitRate == 0.0) {
        oss << "0.0";
    } else {
        oss << std::fixed << std::setprecision(4) << safeHitRate;
    }

    oss << ",\"pv\":[";
    for (std::size_t i = 0; i < stats.pv.size(); ++i) {
        if (i > 0) {
            oss << ',';
        }
        oss << '[' << stats.pv[i].r << ',' << stats.pv[i].c << ']';
    }
    oss << "]";

    oss << ",\"top_moves\":[";
    for (std::size_t i = 0; i < stats.topMoves.size(); ++i) {
        if (i > 0) {
            oss << ',';
        }
        oss << '[' << stats.topMoves[i].move.r << ',' << stats.topMoves[i].move.c << ','
            << stats.topMoves[i].score << ']';
    }
    oss << "]}";

    return oss.str();
}

void StderrMetricsObserver::onMovePlayed(const Board& /*board*/, Move move, Stone stone,
                                         const SearchStats* stats) {
    if (stats == nullptr) {
        return;
    }
    err_ << formatMetricsJson(move, stone, *stats) << '\n' << std::flush;
}

void ConsoleBoardObserver::onGameStart(Stone botStone, Stone humanStone) {
    err_ << "[GAME START] BOT=" << toString(botStone) << " HUMAN=" << toString(humanStone) << '\n'
         << std::flush;
}

void ConsoleBoardObserver::onMovePlayed(const Board& board, Move move, Stone stone,
                                        const SearchStats* /*stats*/) {
    err_ << "[TURN " << board.moveCount() << "] " << toString(stone) << " -> (" << move.r << ", "
         << move.c << ")\n";
    renderBoard(board, move);
}

void ConsoleBoardObserver::onInvalidInput(std::string_view reason) {
    err_ << "[INVALID INPUT] " << reason << '\n' << std::flush;
}

void ConsoleBoardObserver::onGameOver(const Board& /*board*/, std::string_view resultMsg) {
    err_ << "[GAME OVER] " << resultMsg << '\n' << std::flush;
}

void ConsoleBoardObserver::renderBoard(const Board& board, Move lastMove) const {
    err_ << "    ";
    for (int c = 0; c < Board::kSize; ++c) {
        err_ << std::setw(2) << c << ' ';
    }
    err_ << '\n';

    for (int r = 0; r < Board::kSize; ++r) {
        err_ << std::setw(2) << r << "  ";
        for (int c = 0; c < Board::kSize; ++c) {
            const Stone s = board.at(r, c);
            const bool isLast = (r == lastMove.r && c == lastMove.c);
            char glyph = '.';
            if (s == Stone::Black) {
                glyph = 'X';
            } else if (s == Stone::White) {
                glyph = 'O';
            }
            if (isLast) {
                err_ << '[' << glyph << ']';
            } else {
                err_ << ' ' << glyph << ' ';
            }
        }
        err_ << '\n';
    }
    err_ << std::flush;
}

}  // namespace omok
