#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace omok {

inline constexpr int kBoardSize = 15;
inline constexpr int kBoardCells = kBoardSize * kBoardSize;
inline constexpr int kMaxForbiddenRecursionDepth = 16;

inline constexpr std::array<std::pair<int, int>, 4> kDirections = {{
    {0, 1},   // Horizontal
    {1, 0},   // Vertical
    {1, 1},   // Main diagonal (\)
    {1, -1},  // Anti-diagonal (/)
}};

enum class Stone : std::uint8_t {
    Empty = 0,
    Black = 1,
    White = 2,
};

constexpr Stone opposite(Stone s) noexcept {
    if (s == Stone::Black) {
        return Stone::White;
    }
    if (s == Stone::White) {
        return Stone::Black;
    }
    return Stone::Empty;
}

constexpr std::string_view toString(Stone s) noexcept {
    switch (s) {
        case Stone::Black:
            return "BLACK";
        case Stone::White:
            return "WHITE";
        case Stone::Empty:
        default:
            return "EMPTY";
    }
}

struct Move {
    int r = -1;
    int c = -1;

    constexpr bool isValid() const noexcept {
        return r >= 0 && r < kBoardSize && c >= 0 && c < kBoardSize;
    }

    constexpr bool operator==(const Move&) const noexcept = default;
};

inline constexpr Move kInvalidMove{-1, -1};

struct RuleConfig {
    Stone firstMoverStone = Stone::Black;
    Stone forbiddenStone = Stone::Black;
};

enum class ForbiddenType : std::uint8_t {
    None = 0,
    Overline = 1,
    DoubleFour = 2,
    DoubleThree = 3,
};

constexpr std::string_view toString(ForbiddenType f) noexcept {
    switch (f) {
        case ForbiddenType::Overline:
            return "OVERLINE";
        case ForbiddenType::DoubleFour:
            return "DOUBLE_FOUR";
        case ForbiddenType::DoubleThree:
            return "DOUBLE_THREE";
        case ForbiddenType::None:
        default:
            return "NONE";
    }
}

enum class IoStatus : std::uint8_t {
    Ok = 0,
    Invalid = 1,
    Eof = 2,
};

// Default Lazy SMP worker count: assumes 2-way hyperthreading/SMT so physical cores ~=
// hardware_concurrency() / 2, clamped to at least 1.
inline int defaultThreadCount() noexcept {
    const unsigned int hw = std::thread::hardware_concurrency();
    return (hw >= 2U) ? static_cast<int>(hw / 2U) : 1;
}

enum class AnalyzeSide { Both, Black, White };

struct BotConfig {
    std::string strategy = "best";
    int hardTimeMs = 1650;
    int softTimeMs = 900;
    int ttMb = 32;
    int threads = defaultThreadCount();
    std::uint64_t maxNodes = 0ULL;
    std::string opening;
    bool debug = false;
    bool showBoard = false;
    bool enableVcf = true;   // false => skip attack/defense VCF + VCT stages (pure Alpha-Beta).
    bool enableBook = true;  // false => OpeningBook disabled (--no-book).
    bool enablePonder = true;
    int strength = 100;           // Continuous strength knob 0..100 (100 = full engine).
    double rootTemp = 0.0;        // Softmax temperature for root sampling (0.0 = deterministic).
    int rootTopK = 1;             // Top-K root candidates considered for softmax sampling.
    double missFourBlockProb = 0.0;  // Probability of missing opponent's 4-in-a-row defense.
    std::uint64_t seed = 0ULL;    // RNG seed (0 = time-based auto-seed when stochastic).
    bool analyze = false;
    int analyzeMs = 1650;
    int multiPv = 3;
    int analyzeFrom = 0;  // --analyze-from: earlier plies are replayed but not analyzed.
    AnalyzeSide analyzeSide = AnalyzeSide::Both;  // --analyze-side B|W|both.
    RuleConfig ruleConfig{};
};

struct ScoredMove {
    Move move{};
    int score = 0;
};

struct SearchStats {
    int turn = 0;
    int timeMs = 0;
    int depth = 0;
    std::uint64_t nodes = 0;
    std::uint64_t nps = 0;
    int candidates = 0;
    int score = 0;
    bool vcf = false;
    double ttHitRate = 0.0;
    std::vector<Move> pv;
    std::vector<ScoredMove> topMoves;
};

struct SearchResult {
    Move move{};
    SearchStats stats{};
};

struct PonderStats {
    Move predicted = kInvalidMove;
    bool hit = false;
    int depth = 0;
    std::int64_t stopUs = 0;
};

using Clock = std::chrono::steady_clock;
using TimePoint = Clock::time_point;

// Optional observation sink for diagnosis tooling. Search fills it only when attached
// (null by default) and never reads it back, so play is unaffected.
struct RootTrace {
    struct Entry {
        Move move{};
        int order = -1;        // Position in the root order when last scored.
        int depth = 0;         // Deepest iteration that scored the move (bound or exact).
        int score = 0;         // Score at that depth.
        bool exact = false;    // True when that score was inside the window.
        int exactDepth = 0;    // Deepest iteration with an exact score (0 = never).
        int exactScore = 0;
        int scoredCount = 0;   // Iterations that scored the move.
        int reSearches = 0;    // Iterations that needed a PVS re-search.
    };
    std::vector<Move> generated;  // Generator output before the kMaxRootMoves cap.
    std::vector<Move> rootOrder;  // Moves handed to iterative deepening after the cap/filters.
    std::vector<Entry> entries;
    int completedDepth = 0;
    std::string shortcut;  // Non-empty when the turn ended before iterative deepening.

    void note(Move m, int order, int depth, int score, bool exact, bool reSearched) {
        Entry* e = nullptr;
        for (Entry& cur : entries) {
            if (cur.move == m) { e = &cur; break; }
        }
        if (e == nullptr) {
            entries.push_back(Entry{});
            e = &entries.back();
            e->move = m;
        }
        e->order = order;
        e->depth = depth;
        e->score = score;
        e->exact = exact;
        ++e->scoredCount;
        if (reSearched) ++e->reSearches;
        if (exact) {
            e->exactDepth = depth;
            e->exactScore = score;
        }
    }
};

struct SearchContext {
    TimePoint turnStart{};
    TimePoint softDeadline{};
    TimePoint deadline{};
    int hardTimeMs = 1650;
    int softTimeMs = 900;
    int threads = defaultThreadCount();
    std::uint64_t maxNodes = 0ULL;
    int turnNumber = 1;
    bool enableVcf = true;
    bool enableBook = true;
    double rootTemp = 0.0;
    int rootTopK = 1;
    double missFourBlockProb = 0.0;
    std::uint64_t seed = 0ULL;
    bool useTimeLimit = true;  // Unset for node-budget regression runs.
    RootTrace* rootTrace = nullptr;  // Diagnosis sink; null in normal play.
};

}  // namespace omok
