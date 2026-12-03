#include "omok/vcf_strategy.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

#include "omok/incremental_evaluator.hpp"

namespace omok {

static constexpr bool kEnableQSearch = true;
static constexpr bool kEnableCountermoveAndMalus = true;
static constexpr bool kEnableDynamicTime = true;
static constexpr bool kEnableDefenseVct = true;
static constexpr bool kEnableSafeRfp = true;
static constexpr bool kEnableNullMove = false;
static constexpr bool kEnableThreatAwarePruning = true;
static constexpr bool kEnableDeferredTtMove = true;
static constexpr bool kEnableLeafVcf = false;
static constexpr bool kEnablePassThreatGating = false;
static constexpr bool kEnableRootSafetyFilter = false;
static constexpr bool kEnablePostVerification = false;
static constexpr bool kEnableDecisionDefense = true;
static constexpr bool kDefenseGuardOnVct = true;
static constexpr bool kDefenseCheckVct = true;

namespace {

constexpr int kInfScore = 10000000;
constexpr int kMateScore = TranspositionTable::kMateScore;
constexpr int kMateThreshold = TranspositionTable::kMateThreshold;
constexpr std::uint64_t kTimeCheckInterval = 512ULL;  // Check steady_clock every 512 nodes.
constexpr std::uint64_t kSmallNodeCapCheckInterval = 64ULL;
constexpr int kHistoryMax = 16384;
constexpr int kFourThreatThreshold = 3200;
constexpr int kOpenThreeThreshold = 2200;
constexpr int kOpenFourCheckScore = 16200;
constexpr int kQSearchOpenFourThreshold = 16000;
constexpr int kQSearchMaxDepth = 4;
constexpr int kRfpMarginPerDepth = 1800;
constexpr int kPvVcfTriggerEval = 3500;
constexpr int kPvVcfMaxPlies = 12;
constexpr std::uint64_t kPvVcfMaxNodes = 300ULL;
constexpr int kNoOpenThree = -1;
constexpr int kOpenThreeTimedOut = -2;
constexpr auto threatCode(pattern4::LineClass c) noexcept {
    return pattern4::kThreatCode[static_cast<std::size_t>(c)];
}

int openFourDirection(pattern4::DirPack pack) noexcept {
    for (int dir = 0; dir < 4; ++dir) {
        if (pattern4::dirCode(pack, dir) == threatCode(pattern4::LineClass::Flex4)) {
            return dir;
        }
    }
    return -1;
}

bool createsFourOrFive(pattern4::DirPack pack) noexcept {
    for (int dir = 0; dir < 4; ++dir) {
        const auto code = pattern4::dirCode(pack, dir);
        if (code >= threatCode(pattern4::LineClass::Block4) &&
            code <= threatCode(pattern4::LineClass::Five)) {
            return true;
        }
    }
    return false;
}

constexpr std::size_t colorIndex(Stone s) noexcept {
    return (s == Stone::Black) ? 0U : 1U;
}

constexpr std::size_t cellIndex(Move m) noexcept {
    return static_cast<std::size_t>(m.r * kBoardSize + m.c);
}

int computeElapsedMs(TimePoint startPoint) noexcept {
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - startPoint).count();
    return elapsed > 0 ? static_cast<int>(elapsed) : 0;
}

int computeRemainingMs(TimePoint deadline) noexcept {
    const auto rem =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return rem > 0 ? static_cast<int>(rem) : 0;
}

std::uint64_t computeSafeNps(std::uint64_t nodes, int timeMs) noexcept {
    if (timeMs <= 0) {
        return nodes;
    }
    return (nodes * 1000ULL) / static_cast<std::uint64_t>(timeMs);
}

std::uint64_t splitMix64(std::uint64_t& state) noexcept {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31U);
}

std::uint64_t makeTurnRngState(std::uint64_t seed, std::uint64_t boardHash,
                               int turnNumber) noexcept {
    std::uint64_t s = seed;
    if (s == 0ULL) {
        thread_local std::uint64_t autoNonce = 0ULL;
        ++autoNonce;
        const auto ticks = static_cast<std::uint64_t>(Clock::now().time_since_epoch().count());
        s = ticks ^ (autoNonce * 0x9E3779B97F4A7C15ULL);
    }
    s ^= boardHash * 0x9E3779B97F4A7C15ULL;
    s ^= static_cast<std::uint64_t>(turnNumber) * 0xBF58476D1CE4E5B9ULL;
    return splitMix64(s);
}

double nextUniform01(std::uint64_t& rng) noexcept {
    return static_cast<double>(splitMix64(rng) >> 11U) * (1.0 / 9007199254740992.0);
}

std::size_t sampleSoftmaxIndex(const std::vector<ScoredMove>& pool, double temperature,
                               std::uint64_t& rng) noexcept {
    if (pool.size() <= 1U || temperature <= 0.0) {
        return 0U;
    }
    constexpr int kScoreClamp = 30000;
    int maxScore = std::clamp(pool.front().score, -kScoreClamp, kScoreClamp);
    for (std::size_t i = 1U; i < pool.size(); ++i) {
        maxScore = std::max(maxScore, std::clamp(pool[i].score, -kScoreClamp, kScoreClamp));
    }
    double sumW = 0.0;
    std::vector<double> weights(pool.size(), 0.0);
    for (std::size_t i = 0U; i < pool.size(); ++i) {
        const double diff =
            static_cast<double>(std::clamp(pool[i].score, -kScoreClamp, kScoreClamp) - maxScore);
        const double scaled = diff / temperature;
        const double w = (scaled < -60.0) ? 0.0 : std::exp(scaled);
        weights[i] = w;
        sumW += w;
    }
    if (sumW <= 0.0) {
        return 0U;
    }
    double target = nextUniform01(rng) * sumW;
    for (std::size_t i = 0U; i < weights.size(); ++i) {
        target -= weights[i];
        if (target <= 0.0) {
            return i;
        }
    }
    return weights.size() - 1U;
}

}  // namespace

constexpr VcfSearchStrategy::OpenThreeMode VcfSearchStrategy::kOpenThreeMode =
#ifdef OMOK_E4_MODE
    static_cast<OpenThreeMode>(OMOK_E4_MODE);
#else
    OpenThreeMode::Restrict;  // E4 mode 1: STC +27.6 ± 16.9 Elo (H1); Mate/Extend variants failed puzzles
#endif

VcfSearchStrategy::SearchWorker::SearchWorker(int id, const WinChecker& winChecker,
                                              const RenjuRuleChecker& renjuChecker,
                                              std::unique_ptr<ISearchEvaluator> eval)
    : threadId(id), evaluator(std::move(eval)), vcfSearcher(winChecker, renjuChecker) {
    for (auto& arr : history) {
        arr.fill(0);
    }
    for (auto& arr : countermoves) {
        arr.fill(kInvalidMove);
    }
    for (auto& k : killers) {
        k[0] = kInvalidMove;
        k[1] = kInvalidMove;
    }
    pvLength.fill(0);
}

void VcfSearchStrategy::SearchWorker::prepareNewTurn() noexcept {
    vcfSearcher.newTurn();
    ageHistory();
    for (auto& arr : countermoves) {
        arr.fill(kInvalidMove);
    }
    for (auto& k : killers) {
        k[0] = kInvalidMove;
        k[1] = kInvalidMove;
    }
    timeUp = false;
    nodes = 0ULL;
    nextTimeCheck = 0ULL;
    reportedNodes = 0ULL;
    ttProbes = 0ULL;
    ttHits = 0ULL;
    pvLength.fill(0);

    bestMove = kInvalidMove;
    bestScore = 0;
    completedDepth = 0;
    bestPv.clear();
    topMoves.clear();
    hasResult = false;
    rootTrace = nullptr;
}

void VcfSearchStrategy::SearchWorker::ageHistory() noexcept {
    for (auto& sideHist : history) {
        for (int& h : sideHist) {
            h /= 2;
        }
    }
}

void VcfSearchStrategy::SearchWorker::recordKiller(int ply, Move m) noexcept {
    if (ply < 0 || ply >= kMaxPly || !m.isValid()) {
        return;
    }
    auto& slot = killers[static_cast<std::size_t>(ply)];
    if (slot[0] != m) {
        slot[1] = slot[0];
        slot[0] = m;
    }
}

void VcfSearchStrategy::SearchWorker::recordHistory(Stone sideToMove, Move m,
                                                    int depth) noexcept {
    if (sideToMove == Stone::Empty || !m.isValid()) {
        return;
    }
    int& h = history[colorIndex(sideToMove)][cellIndex(m)];
    const int bonus = std::min(depth * depth * 32, 2048);
    h += bonus - (h * bonus) / kHistoryMax;
}

void VcfSearchStrategy::SearchWorker::penalizeHistory(Stone sideToMove, Move m,
                                                      int depth) noexcept {
    if (sideToMove == Stone::Empty || !m.isValid()) {
        return;
    }
    int& h = history[colorIndex(sideToMove)][cellIndex(m)];
    const int malus = std::min(depth * depth * 16, 1024);
    h += -malus - (h * malus) / kHistoryMax;
}

VcfSearchStrategy::VcfSearchStrategy(const WinChecker& winChecker,
                                     const RenjuRuleChecker& renjuChecker,
                                     std::unique_ptr<ISearchEvaluator> evaluator,
                                     std::size_t ttSizeMb, int maxDepth)
    : winChecker_(winChecker),
      renjuChecker_(renjuChecker),
      moveGenerator_(winChecker, renjuChecker),
      tt_(ttSizeMb),
      maxDepth_(std::clamp(maxDepth, 1, kMaxIterDepth)),
      mainWorker_(0, winChecker, renjuChecker, std::move(evaluator)) {}

VcfSearchStrategy::~VcfSearchStrategy() {
    stopPonder();
    shutdownThreadPool();
}

void VcfSearchStrategy::startPonder(const Board& board, Stone opponent, Move predictedReply,
                                    const SearchContext& ctx) {
    stopPonder();
    if (!ponderAdvancedGeneration_) {
        tt_.newGeneration();
        ponderAdvancedGeneration_ = true;
    }
    activeThreads_ = 1;
    stopSearch_.store(false, std::memory_order_relaxed);
    sharedNodes_.store(0ULL, std::memory_order_relaxed);
    ponderPrediction_ = kInvalidMove;
    mainWorker_.completedDepth = 0;
    // One background worker even with --threads 1; no normal search overlaps it.
    ponderThread_ = std::thread([this, board, opponent, predictedReply, maxNodes = ctx.maxNodes] {
        if (stopSearch_.load(std::memory_order_relaxed)) {
            return;
        }
        Board predictedBoard = board;
        Move reply = predictedReply;
        if (!isLegalMove(predictedBoard, reply, opponent)) {
            const auto replies = moveGenerator_.generate(predictedBoard, opponent);
            if (replies.empty() || stopSearch_.load(std::memory_order_relaxed)) {
                return;
            }
            reply = replies.front();
        }
        if (stopSearch_.load(std::memory_order_relaxed) ||
            !predictedBoard.makeMove(reply, opponent) ||
            winChecker_.checkWin(predictedBoard, reply, opponent) || predictedBoard.isFull()) {
            return;
        }
        ponderPrediction_ = reply;
        smpJob_.rootBoard = predictedBoard;
        smpJob_.sideToMove = opposite(opponent);
        smpJob_.rootOrder = moveGenerator_.generate(predictedBoard, smpJob_.sideToMove);
        if (smpJob_.rootOrder.size() > static_cast<std::size_t>(kMaxRootMoves)) {
            smpJob_.rootOrder.resize(kMaxRootMoves);
        }
        smpJob_.maxDepth = maxDepth_;
        smpJob_.hardDeadline = TimePoint::max();
        smpJob_.maxNodes = maxNodes;
        // Uninterruptible proof searches are deliberately excluded from pondering.
        smpJob_.enableVcf = false;
        if (!stopSearch_.load(std::memory_order_relaxed)) {
            runHelperSearch(mainWorker_);
        }
    });
}

PonderStats VcfSearchStrategy::stopPonder(Move actualReply) noexcept {
    PonderStats stats{};
    if (!ponderThread_.joinable()) {
        return stats;
    }
    const auto start = Clock::now();
    stopSearch_.store(true, std::memory_order_relaxed);
    ponderThread_.join();
    stats.predicted = ponderPrediction_;
    stats.hit = ponderPrediction_.isValid() && actualReply == ponderPrediction_;
    stats.depth = ponderPrediction_.isValid() ? mainWorker_.completedDepth : 0;
    stats.stopUs = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count();
    return stats;
}

void VcfSearchStrategy::ensureThreadPool(int desiredThreads) {
    const int desiredHelpers = std::max(0, desiredThreads - 1);
    if (desiredHelpers == poolHelperCount_) {
        return;
    }

    if (poolHelperCount_ > 0) {
        shutdownThreadPool();
    }

    if (desiredHelpers == 0) {
        return;
    }

    poolShutdown_ = false;
    jobGeneration_ = 0ULL;
    pendingHelpers_ = 0;

    helperWorkers_.reserve(static_cast<std::size_t>(desiredHelpers));
    helperThreads_.reserve(static_cast<std::size_t>(desiredHelpers));
    for (int i = 0; i < desiredHelpers; ++i) {
        auto eval = std::make_unique<IncrementalPatternEvaluator>(renjuChecker_.ruleConfig());
        helperWorkers_.push_back(
            std::make_unique<SearchWorker>(i + 1, winChecker_, renjuChecker_, std::move(eval)));
    }
    for (int i = 0; i < desiredHelpers; ++i) {
        helperThreads_.emplace_back(&VcfSearchStrategy::helperThreadLoop, this,
                                    static_cast<std::size_t>(i));
    }
    poolHelperCount_ = desiredHelpers;
}

void VcfSearchStrategy::shutdownThreadPool() noexcept {
    if (helperThreads_.empty()) {
        helperWorkers_.clear();
        poolHelperCount_ = 0;
        return;
    }
    stopSearch_.store(true, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(poolMutex_);
        poolShutdown_ = true;
    }
    poolWakeCv_.notify_all();
    for (std::thread& t : helperThreads_) {
        if (t.joinable()) {
            t.join();
        }
    }
    helperThreads_.clear();
    helperWorkers_.clear();
    poolHelperCount_ = 0;
    pendingHelpers_ = 0;
}

void VcfSearchStrategy::helperThreadLoop(std::size_t helperIdx) {
    SearchWorker& worker = *helperWorkers_[helperIdx];
    std::uint64_t seenGen = 0ULL;

    while (true) {
        {
            std::unique_lock<std::mutex> lock(poolMutex_);
            poolWakeCv_.wait(lock,
                             [&]() { return poolShutdown_ || (jobGeneration_ != seenGen); });
            if (poolShutdown_) {
                return;
            }
            seenGen = jobGeneration_;
        }

        runHelperSearch(worker);

        {
            std::lock_guard<std::mutex> lock(poolMutex_);
            --pendingHelpers_;
            if (pendingHelpers_ == 0) {
                poolDoneCv_.notify_one();
            }
        }
    }
}

void VcfSearchStrategy::startHelperBatch() {
    {
        std::lock_guard<std::mutex> lock(poolMutex_);
        pendingHelpers_ = poolHelperCount_;
        ++jobGeneration_;
    }
    poolWakeCv_.notify_all();
}

void VcfSearchStrategy::stopAndWaitHelpers() noexcept {
    stopSearch_.store(true, std::memory_order_relaxed);
    std::unique_lock<std::mutex> lock(poolMutex_);
    poolDoneCv_.wait(lock, [&]() { return pendingHelpers_ == 0; });
}

bool VcfSearchStrategy::shouldHelperSkipDepth(int threadId, int depth, int maxDepth) noexcept {
    if (threadId <= 0 || depth >= maxDepth) {
        return false;
    }
    // Stagger odd-id helpers at depth 1 so half the pool starts directly at depth 2.
    if (depth == 1) {
        return (threadId % 2) == 1;
    }
    if (depth < 3) {
        return false;
    }
    // 4-lane Lazy SMP skip schedule so 2T/4T/8T all diversify while maintaining strong coverage
    // across critical Omok depths (7..11).
    switch (threadId % 4) {
        case 1:
            return (depth >= 4) && ((depth % 2) == 0);  // 2, 3, 5, 7, 9, 11...
        case 2:
            return (depth >= 3) && ((depth % 2) == 1);  // 1, 2, 4, 6, 8, 10...
        case 3:
            return (depth == 3) || (depth == 6) || (depth == 8) || (depth == 11);  // 2, 4, 5, 7, 9, 10...
        default:
            return (depth == 4) || (depth == 7) || (depth == 10);  // 1, 2, 3, 5, 6, 8, 9, 11...
    }
}

std::vector<Move> VcfSearchStrategy::diversifyRootOrder(const std::vector<Move>& baseOrder,
                                                        int threadId, std::uint64_t boardHash) {
    std::vector<Move> order = baseOrder;
    const std::size_t n = order.size();
    if (n <= 1U || threadId <= 0) {
        return order;
    }

    std::uint64_t rng =
        boardHash ^ (static_cast<std::uint64_t>(threadId) * 0x9E3779B97F4A7C15ULL + 0xA5A5A5A5ULL);

    // Every 3rd helper promotes an alternative top candidate to index 0 to probe PV switches early.
    if ((threadId % 3) == 0 && n >= 2U) {
        const std::size_t altMax = std::min<std::size_t>(n - 1U, 3U);
        const std::size_t altIdx =
            1U + (static_cast<std::size_t>(threadId / 3 - 1) % altMax);
        std::swap(order[0], order[altIdx]);
    }

    // Permute top tier [1..tierEnd) and tail [tierEnd..n) separately to preserve strong ordering
    // while giving every helper genuinely distinct root search trees.
    const std::size_t tierEnd = std::min<std::size_t>(n, 8U);
    for (std::size_t i = tierEnd; i > 2U; --i) {
        const std::size_t j = 1U + static_cast<std::size_t>(splitMix64(rng) % (i - 1U));
        std::swap(order[i - 1U], order[j]);
    }
    for (std::size_t i = n; i > tierEnd + 1U; --i) {
        const std::size_t span = i - tierEnd;
        const std::size_t j = tierEnd + static_cast<std::size_t>(splitMix64(rng) % span);
        std::swap(order[i - 1U], order[j]);
    }

    return order;
}

bool VcfSearchStrategy::checkTimeout(SearchWorker& w) noexcept {
    if (w.timeUp) {
        return true;
    }
    if (stopSearch_.load(std::memory_order_relaxed)) {
        w.timeUp = true;
        return true;
    }
    if (activeThreads_ == 1 && w.maxNodes > 0ULL && w.nodes >= w.maxNodes) {
        w.timeUp = true;
        return true;
    }
    if (w.nodes >= w.nextTimeCheck) {
        const std::uint64_t interval =
            (activeThreads_ > 1 && w.maxNodes > 0ULL && w.maxNodes < 16384ULL)
                ? kSmallNodeCapCheckInterval
                : kTimeCheckInterval;
        w.nextTimeCheck = w.nodes + interval;

        if (activeThreads_ > 1) {
            if (stopSearch_.load(std::memory_order_relaxed)) {
                w.timeUp = true;
                return true;
            }
            if (w.maxNodes > 0ULL) {
                const std::uint64_t delta = w.nodes - w.reportedNodes;
                w.reportedNodes = w.nodes;
                const std::uint64_t total =
                    sharedNodes_.fetch_add(delta, std::memory_order_relaxed) + delta;
                if (total >= w.maxNodes) {
                    stopSearch_.store(true, std::memory_order_relaxed);
                    w.timeUp = true;
                    return true;
                }
            }
        }
        if (Clock::now() >= w.hardDeadline) {
            if (activeThreads_ > 1) {
                stopSearch_.store(true, std::memory_order_relaxed);
            }
            w.timeUp = true;
            return true;
        }
    }
    return false;
}

bool VcfSearchStrategy::isLegalMove(const Board& board, Move m, Stone sideToMove) const noexcept {
    return m.isValid() && board.isEmpty(m) && !renjuChecker_.isForbidden(board, m, sideToMove);
}

int VcfSearchStrategy::restrictOpenThreeReplies(Board& board, Stone defender,
                                               std::array<ScoredMove, kBoardCells>& moves,
                                               int count, TimePoint deadline) const {
    const Stone attacker = opposite(defender);
    const Stone forbidden = renjuChecker_.ruleConfig().forbiddenStone;
    const bool attackForbidden = attacker == forbidden;
    const auto& attackLut = pattern4::LineLut::get(attacker, attackForbidden);
    const auto& defenseLut = pattern4::LineLut::get(defender, defender == forbidden);
    std::array<Move, kBoardCells> points;
    int pointCount = 0;
    Move witness = kInvalidMove;
    int witnessDir = -1;
    bool hasLegalPoint = false;
    for (int r = 0; r < kBoardSize; ++r) {
        if ((r & 3) == 0 && (stopSearch_.load(std::memory_order_relaxed) || Clock::now() >= deadline)) {
            return kOpenThreeTimedOut;
        }
        unsigned bits = board.emptyRowMask(r) & board.adjRowMask(attacker, r);
        while (bits != 0U) {
            const int c = std::countr_zero(bits);
            bits &= bits - 1U;
            // The directional LUT classifies the position after a hypothetical attack move.
            const auto pack = pattern4::packCell(board, r, c, attackLut);
            const int dir = openFourDirection(pack);
            if (dir < 0) {
                continue;
            }
            const Move m{r, c};
            // Keep geometric points even if currently forbidden: a block could also remove
            // the second threat that makes one of those moves illegal.
            points[static_cast<std::size_t>(pointCount++)] = m;
            if (witnessDir >= 0 || renjuChecker_.isForbidden(board, m, attacker)) {
                continue;
            }
            hasLegalPoint = true;
            int rawThrees = 0;
            if (attackForbidden) {
                for (int d = 0; d < 4; ++d) {
                    if (pattern4::dirCode(pack, d) == threatCode(pattern4::LineClass::Flex3)) {
                        ++rawThrees;
                    }
                }
            }
            // A legal move with at most one geometric three cannot become a double-three
            // through an indirect change to the legality of a three's continuation.
            if (rawThrees < 2) {
                witness = m;
                witnessDir = dir;
            }
        }
    }
    if (!hasLegalPoint) {
        return kNoOpenThree;
    }

    std::array<bool, kBoardCells> touchesWitness{};
    if (witnessDir >= 0) {
        const auto [dr, dc] = kDirections[static_cast<std::size_t>(witnessDir)];
        for (int k = -4; k <= 4; ++k) {
            const Move m{witness.r + k * dr, witness.c + k * dc};
            if (board.isEmpty(m)) {
                touchesWitness[cellIndex(m)] = true;
            }
        }
    }

    auto isReply = [&](Move m) {
        const bool counter = createsFourOrFive(pattern4::packCell(board, m.r, m.c, defenseLut));
        if ((!counter && witnessDir >= 0 && !touchesWitness[cellIndex(m)]) ||
            renjuChecker_.isForbidden(board, m, defender)) {
            return false;
        }
        if (counter) {
            return true;
        }
        board.makeMove(m, defender);
        bool stopsThreat = true;
        for (int i = 0; i < pointCount; ++i) {
            const Move f = points[static_cast<std::size_t>(i)];
            if (board.isEmpty(f) &&
                openFourDirection(pattern4::packCell(board, f.r, f.c, attackLut)) >= 0 &&
                !renjuChecker_.isForbidden(board, f, attacker)) {
                stopsThreat = false;
                break;
            }
        }
        board.unmakeMove();
        return stopsThreat;
    };

    int replies = 0;
    for (int i = 0; i < count; ++i) {
        if ((i & 15) == 0 && (stopSearch_.load(std::memory_order_relaxed) || Clock::now() >= deadline)) {
            return kOpenThreeTimedOut;
        }
        const ScoredMove sm = moves[static_cast<std::size_t>(i)];
        if (isReply(sm.move)) {
            moves[static_cast<std::size_t>(replies++)] = sm;
        }
    }
    if (witnessDir < 0) {
        // Rare recursive-legality case: the non-forbidden defender's stone can change which
        // of the attacker's geometric threes are legal even outside the generator's radius.
        for (int r = 0; r < kBoardSize; ++r) {
            if (stopSearch_.load(std::memory_order_relaxed) || Clock::now() >= deadline) {
                return kOpenThreeTimedOut;
            }
            unsigned bits = board.emptyRowMask(r) & ~static_cast<unsigned>(board.dist2RowMask(r));
            while (bits != 0U) {
                const Move m{r, std::countr_zero(bits)};
                bits &= bits - 1U;
                if (isReply(m)) {
                    moves[static_cast<std::size_t>(replies++)] =
                        ScoredMove{m, moveGenerator_.heuristicMoveScore(board, m, defender)};
                }
            }
        }
    }
    return replies;
}

Move VcfSearchStrategy::chooseOpeningMove(const Board& board, Stone sideToMove) const noexcept {
    return openingBook_.choose(board, sideToMove, renjuChecker_);
}

bool VcfSearchStrategy::leafVcf(SearchWorker& w, Stone sideToMove, int ply, int& outScore) {
    // O(1) gate. A zero count guarantees the pattern is absent (counts may only over-estimate):
    // no four/five on board (qsearch / ForcedDefense own those nodes) and enough own three
    // material for a VCF to start. An own open three alone is already resolved by qsearch
    // (open four), so the gate is "open three or two closed threes".
    const TacticalSummary ts = w.evaluator->tacticalSummary(sideToMove);
    if (ts.ownFive != 0 || ts.oppFive != 0 || ts.ownFour != 0 || ts.oppFour != 0 ||
        (ts.ownOpenThree == 0 && ts.ownClosedThree < 2)) {
        return false;
    }

    if (activeThreads_ > 1 && stopSearch_.load(std::memory_order_relaxed)) {
        w.timeUp = true;
        return false;
    }

    VcfLimits limits{};
    limits.maxPlies = kLeafVcfMaxPlies;
    limits.deadline = w.hardDeadline;
    limits.maxNodes = kLeafVcfMaxNodes;

    const VcfResult res = w.vcfSearcher.findWinningVcfInPlace(w.board, sideToMove, limits);
    w.nodes += res.nodes;
    if (res.timedOut) {
        w.timeUp = true;
        return false;
    }
    if (!res.found || res.pv.empty()) {
        return false;
    }

    const int extraPlies = (res.finalThreatCount > 0) ? 2 : 0;
    outScore = kMateScore - (ply + static_cast<int>(res.pv.size()) + extraPlies);
    const std::size_t p = static_cast<std::size_t>(ply);
    w.pvTable[p][0] = res.firstMove;
    w.pvLength[p] = 1;
    return true;
}

int VcfSearchStrategy::qsearch(SearchWorker& w, Stone sideToMove, int alpha, int beta, int ply,
                               int qDepth) {
    ++w.nodes;
    if (checkTimeout(w)) {
        return 0;
    }

    Board& board = w.board;
    if (board.isFull()) {
        return 0;
    }

    if (qDepth >= kQSearchMaxDepth || ply >= kMaxPly - 1) {
        return w.evaluator->evaluateCurrent(sideToMove);
    }

    const std::size_t p = static_cast<std::size_t>(ply);

    // O(1) gating (EXP-009a): with no five/four on board for either side, status is Normal,
    // so stand-pat can be resolved before any candidate generation. Moves with
    // score >= kQSearchOpenFourThreshold need an own open three (open four) or two own
    // threes (double four), or an opponent open three to defend; without those, qsearch
    // can only return stand-pat.
    {
        const TacticalSummary ts = w.evaluator->tacticalSummary(sideToMove);
        if (ts.ownFive == 0 && ts.oppFive == 0 && ts.ownFour == 0 && ts.oppFour == 0) {
            const int pat = w.evaluator->evaluateCurrent(sideToMove);
            if (pat >= beta) {
                return pat;
            }
            if (pat > alpha) {
                alpha = pat;
            }
            if (qDepth >= 2) {
                return alpha;
            }
            if (ts.ownOpenThree == 0 && ts.oppOpenThree == 0 && ts.ownClosedThree < 2) {
                return alpha;
            }
        }
    }

    auto& moves = w.moveBuf[p];
    int count = 0;
    const bool lazyForbidden = (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
    if (checkTimeout(w)) {
        return 0;
    }
    const TacticalStatus status =
        moveGenerator_.generateForSearch(board, sideToMove, moves, count, lazyForbidden);

    if (checkTimeout(w)) {
        return 0;
    }
    if (status == TacticalStatus::ImmediateWin) {
        return kMateScore - (ply + 1);
    }
    if (status == TacticalStatus::OpponentUnstoppable) {
        return -(kMateScore - (ply + 2));
    }
    if (count == 0) {
        return 0;
    }

    const Stone opp = opposite(sideToMove);

    if (status == TacticalStatus::ForcedDefense) {
        const Move m = moves[0].move;
        if (!board.makeMove(m, sideToMove)) {
            return w.evaluator->evaluateCurrent(sideToMove);
        }
        w.evaluator->onMakeMove(board, m, sideToMove);

        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
        } else {
            score = -qsearch(w, opp, -beta, -alpha, ply + 1, qDepth + 1);
        }

        board.unmakeMove();
        w.evaluator->onUnmakeMove(board, m, sideToMove);
        if (w.timeUp) {
            return 0;
        }
        return score;
    }

    // TacticalStatus::Normal: stand-pat evaluation.
    const int pat = w.evaluator->evaluateCurrent(sideToMove);
    if (pat >= beta) {
        return pat;
    }
    if (pat > alpha) {
        alpha = pat;
    }

    if (qDepth >= 2) {
        return alpha;
    }

    // Search only strong open-4 / double-4 tactical threats (score >= 16000), up to 4 moves.
    std::array<ScoredMove, 16> tacMoves{};
    int tacCount = 0;
    for (int i = 0; i < count; ++i) {
        const ScoredMove sm = moves[static_cast<std::size_t>(i)];
        if (sm.score >= kQSearchOpenFourThreshold) {
            if (tacCount < 16) {
                tacMoves[static_cast<std::size_t>(tacCount++)] = sm;
            }
        }
    }

    int tried = 0;
    for (int i = 0; i < tacCount && tried < 4; ++i) {
        if (checkTimeout(w)) {
            return 0;
        }
        int bestIdx = i;
        for (int j = i + 1; j < tacCount; ++j) {
            if (tacMoves[static_cast<std::size_t>(j)].score >
                tacMoves[static_cast<std::size_t>(bestIdx)].score) {
                bestIdx = j;
            }
        }
        if (bestIdx != i) {
            std::swap(tacMoves[static_cast<std::size_t>(i)],
                      tacMoves[static_cast<std::size_t>(bestIdx)]);
        }

        const Move m = tacMoves[static_cast<std::size_t>(i)].move;
        if (lazyForbidden && renjuChecker_.isForbidden(board, m, sideToMove)) {
            continue;
        }

        if (!board.makeMove(m, sideToMove)) {
            continue;
        }
        w.evaluator->onMakeMove(board, m, sideToMove);

        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
        } else {
            score = -qsearch(w, opp, -beta, -alpha, ply + 1, qDepth + 1);
        }

        board.unmakeMove();
        w.evaluator->onUnmakeMove(board, m, sideToMove);

        if (w.timeUp) {
            return 0;
        }

        ++tried;
        if (score >= beta) {
            return score;
        }
        if (score > alpha) {
            alpha = score;
        }
    }

    return alpha;
}

int VcfSearchStrategy::negamax(SearchWorker& w, Stone sideToMove, int depth, int alpha, int beta,
                               int ply, int extensions, bool allowNull,
                               bool previousOpenThreeExtension) {
    const std::size_t p = static_cast<std::size_t>(ply);
    w.pvLength[p] = 0;

    ++w.nodes;
    if (checkTimeout(w)) {
        return 0;
    }

    Board& board = w.board;
    if (board.isFull()) {
        return 0;
    }

    // Mate-distance pruning.
    const int mateUpper = kMateScore - (ply + 1);
    const int mateLower = -(kMateScore - (ply + 2));
    if (alpha >= mateUpper) {
        return alpha;
    }
    if (beta <= mateLower) {
        return beta;
    }

    if (depth <= 0 || ply >= kMaxPly - 1) {
        if constexpr (kEnableQSearch) {
            if (depth <= 0 && ply < kMaxPly - 2) {
                const int qScore = qsearch(w, sideToMove, alpha, beta, ply, 0);
                if constexpr (kEnableLeafVcf) {
                    // Leaf VCF (EXP-011): only when qsearch neither cut off nor already found a
                    // mate; runs for either side to move so "my move, then opponent VCF" is seen.
                    int vcfScore = 0;
                    if (!w.timeUp && w.enableVcf && qScore < beta && qScore < kMateThreshold &&
                        leafVcf(w, sideToMove, ply, vcfScore)) {
                        return vcfScore;
                    }
                    if (w.timeUp) {
                        return 0;
                    }
                }
                return qScore;
            }
        }
        return w.evaluator->evaluateCurrent(sideToMove);
    }

    const bool isPvNode = (beta - alpha > 1);
    const std::uint64_t hashKey = board.hashForSide(sideToMove);

    int ttScore = 0;
    Move ttMove = kInvalidMove;
    if (tt_.probe(hashKey, depth, alpha, beta, ply, ttScore, ttMove, w.ttProbes, w.ttHits)) {
        if (!isPvNode) {
            return ttScore;
        }
    }

    // TT Move Legality Guard: never trust an unverified TT move.
    if (ttMove.isValid() && !isLegalMove(board, ttMove, sideToMove)) {
        ttMove = kInvalidMove;
    }

    // O(1) tactical snapshot (EXP-009b).
    const TacticalSummary ts = w.evaluator->tacticalSummary(sideToMove);
    const bool noFiveFour =
        (ts.ownFive == 0 && ts.oppFive == 0 && ts.ownFour == 0 && ts.oppFour == 0);

    // Safe Reverse Futility Pruning: only when NO four/five and NO open three exists for
    // either side (false open threes of Black are over-valued by the static eval).
    if (kEnableSafeRfp && !isPvNode && depth <= 3 && std::abs(beta) < kMateThreshold &&
        noFiveFour && ts.oppOpenThree == 0 && ts.ownOpenThree == 0) {
        const int staticEval = w.evaluator->evaluateCurrent(sideToMove);
        if (staticEval - depth * kRfpMarginPerDepth >= beta) {
            return beta;
        }
    }

    // Safe Null-Move Pruning (EXP-010): only in non-PV quiet nodes (no 5/4/open-3 for either side)
    // and away from full-board zugzwang; never two null moves in a row.
    if (kEnableNullMove && allowNull && !isPvNode && depth >= 3 && ply >= 1 &&
        std::abs(beta) < kMateThreshold && noFiveFour && ts.oppOpenThree == 0 &&
        ts.ownOpenThree == 0 && board.moveCount() < 180) {
        const int staticEval = w.evaluator->evaluateCurrent(sideToMove);
        if (staticEval >= beta) {
            const int r = (depth >= 6) ? 3 : 2;
            const int nullDepth = std::max(0, depth - 1 - r);
            const int nullScore = -negamax(w, opposite(sideToMove), nullDepth, -beta, -beta + 1,
                                           ply + 1, extensions, false);
            if (w.timeUp) {
                return 0;
            }
            if (nullScore >= beta && nullScore < kMateThreshold) {
                return beta;
            }
        }
    }

    // Keep the historical heuristic intact when the exact reply mode is disabled.
    const bool threatAware =
        kEnableThreatAwarePruning && !isPvNode && noFiveFour && ts.oppOpenThree > 0 &&
        kOpenThreeMode == OpenThreeMode::Off;
    const bool openThreeGate = kOpenThreeMode != OpenThreeMode::Off && noFiveFour &&
                               ts.oppOpenThree > 0;

    const Stone opp = opposite(sideToMove);
    const bool oppIsForbiddenColor = (opp == renjuChecker_.ruleConfig().forbiddenStone);
    const bool lazyForbidden = (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
    const std::size_t cIdx = colorIndex(sideToMove);
    const Move k0 = w.killers[p][0];
    const Move k1 = w.killers[p][1];
    const Move prevMove = (board.moveCount() > 0) ? board.history().back().move : kInvalidMove;
    const Move cm = (kEnableCountermoveAndMalus && prevMove.isValid())
                        ? w.countermoves[cIdx][cellIndex(prevMove)]
                        : kInvalidMove;

    const int origAlpha = alpha;
    int bestScore = -kInfScore;
    Move bestMove = kInvalidMove;
    int legalTried = 0;
    std::array<Move, 32> quietTried{};
    int quietCount = 0;

    // 100% sound instant-win proof for a move `m` (valid only when the opponent has NO four,
    // i.e. status == Normal): a legal open four / White double four, or a White forbidden-point
    // trap, wins in 3 plies without expanding any child node.
    auto provesInstantWin = [&](Move m, int hScore, int tried) -> bool {
        if (!(hScore >= kOpenFourCheckScore ||
              (oppIsForbiddenColor && hScore >= 3800 && tried < 2))) {
            return false;
        }
        const MoveThreatInfo threatInfo =
            VcfSearcher::analyzeMoveThreats(board, m, sideToMove, lazyForbidden);
        bool provenUnstoppable = (!threatInfo.isImmediateWin && threatInfo.threatCount >= 2);
        if (!provenUnstoppable && !threatInfo.isImmediateWin && oppIsForbiddenColor &&
            threatInfo.threatCount == 1) {
            if (board.makeMove(m, sideToMove)) {
                provenUnstoppable = renjuChecker_.isForbidden(board, threatInfo.threats[0], opp);
                board.unmakeMove();
            }
        }
        return provenUnstoppable;
    };

    // Deferred move generation (EXP-009c): with no five/four on the board for either side the
    // node status is guaranteed Normal, so the (legality-verified) TT move can be searched
    // BEFORE generateForSearch(); a cutoff skips candidate generation and ordering entirely.
    bool ttDeferredDone = false;
    if (kEnableDeferredTtMove && ttMove.isValid() && noFiveFour && !openThreeGate &&
        !(isPvNode && ply == 2)) {
        const int ttH = moveGenerator_.heuristicMoveScore(board, ttMove, sideToMove);
        const bool ttOpenThree = (ttH >= kOpenThreeThreshold);

        if (provesInstantWin(ttMove, ttH, 0)) {
            const int winScore = kMateScore - (ply + 3);
            w.pvTable[p][0] = ttMove;
            w.pvLength[p] = 1;
            tt_.store(hashKey, winScore, std::max(depth, 1), TTBound::Exact, ttMove, ply);
            return winScore;
        }

        if (board.makeMove(ttMove, sideToMove)) {
            w.evaluator->onMakeMove(board, ttMove, sideToMove);

            int score = 0;
            if (winChecker_.checkWin(board, ttMove, sideToMove)) {
                score = kMateScore - (ply + 1);
                w.pvLength[p + 1U] = 0;
            } else {
                score = -negamax(w, opp, depth - 1, -beta, -alpha, ply + 1, extensions);
            }

            board.unmakeMove();
            w.evaluator->onUnmakeMove(board, ttMove, sideToMove);

            if (w.timeUp) {
                return 0;
            }

            ttDeferredDone = true;
            legalTried = 1;
            bestScore = score;
            bestMove = ttMove;

            if (score > alpha) {
                alpha = score;
                w.pvTable[p][0] = ttMove;
                const int childLen = w.pvLength[p + 1U];
                for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                    w.pvTable[p][static_cast<std::size_t>(k + 1)] =
                        w.pvTable[p + 1U][static_cast<std::size_t>(k)];
                }
                w.pvLength[p] = std::min(childLen + 1, kMaxPly);

                if (alpha >= beta) {
                    if (!ttOpenThree) {
                        w.recordKiller(ply, ttMove);
                        w.recordHistory(sideToMove, ttMove, depth);
                        if constexpr (kEnableCountermoveAndMalus) {
                            if (prevMove.isValid()) {
                                w.countermoves[cIdx][cellIndex(prevMove)] = ttMove;
                            }
                        }
                    }
                    tt_.store(hashKey, bestScore, depth, TTBound::Lower, bestMove, ply);
                    return bestScore;
                }
            }

            if constexpr (kEnableCountermoveAndMalus) {
                if (!ttOpenThree) {
                    quietTried[static_cast<std::size_t>(quietCount++)] = ttMove;
                }
            }
        }
    }

    auto& moves = w.moveBuf[p];
    int count = 0;
    if (checkTimeout(w)) {
        return 0;
    }
    const TacticalStatus status =
        moveGenerator_.generateForSearch(board, sideToMove, moves, count, lazyForbidden);
    if (checkTimeout(w)) {
        return 0;
    }

    if (status == TacticalStatus::ImmediateWin) {
        const Move winMove = moves[0].move;
        w.pvTable[p][0] = winMove;
        w.pvLength[p] = 1;
        const int winScore = kMateScore - (ply + 1);
        tt_.store(hashKey, winScore, std::max(depth, 1), TTBound::Exact, winMove, ply);
        return winScore;
    }

    if (status == TacticalStatus::OpponentUnstoppable) {
        const int loseScore = -(kMateScore - (ply + 2));
        tt_.store(hashKey, loseScore, std::max(depth, 1), TTBound::Exact, kInvalidMove, ply);
        return loseScore;
    }

    if (count == 0) {
        return 0;
    }

    bool restrictedReplies = false;
    if (openThreeGate && status == TacticalStatus::Normal) {
        const int replies = restrictOpenThreeReplies(board, sideToMove, moves, count,
                                                     w.hardDeadline);
        if (replies == kOpenThreeTimedOut || checkTimeout(w)) {
            w.timeUp = true;
            return 0;
        }
        if (replies == 0 && kOpenThreeMode != OpenThreeMode::Restrict) {
            // Any legal play concedes an open four followed by an unblockable five.
            const int loseScore = -(kMateScore - (ply + 4));
            tt_.store(hashKey, loseScore, depth, TTBound::Exact, kInvalidMove, ply);
            return loseScore;
        }
        if (replies > 0) {
            count = replies;
            restrictedReplies = true;
        }
    }

    // Ultra-lightweight PV-only Pre-VCF probe at ply == 2 (our 2nd move after opp reply).
    // Proves 1-move VCT setups leading into a forced VCF with negligible CPU cost.
    if (w.enableVcf && status == TacticalStatus::Normal && isPvNode && ply == 2 && depth <= 2 &&
        alpha < kMateThreshold && beta > -kMateThreshold &&
        w.evaluator->evaluateCurrent(sideToMove) >= kPvVcfTriggerEval) {
        if (activeThreads_ > 1 && stopSearch_.load(std::memory_order_relaxed)) {
            w.timeUp = true;
            return 0;
        }
        VcfLimits probeLimits{};
        probeLimits.maxPlies = kPvVcfMaxPlies;
        probeLimits.deadline = w.hardDeadline;
        probeLimits.maxNodes = kPvVcfMaxNodes;

        const VcfResult probe =
            w.vcfSearcher.findWinningVcfInPlace(board, sideToMove, probeLimits);
        if (probe.timedOut) {
            w.timeUp = true;
            return 0;
        }
        if (probe.found && !probe.pv.empty()) {
            const int extraPlies = (probe.finalThreatCount > 0) ? 2 : 0;
            const int matePly = ply + static_cast<int>(probe.pv.size()) + extraPlies;
            const int winScore = kMateScore - matePly;
            w.pvTable[p][0] = probe.firstMove;
            w.pvLength[p] = 1;
            tt_.store(hashKey, winScore, depth, TTBound::Exact, probe.firstMove, ply);
            return winScore;
        }
    }

    const bool openThreeExtension = restrictedReplies && extensions < kMaxExtensions &&
        ply < kMaxPly - 4 &&
        (kOpenThreeMode == OpenThreeMode::Extend ||
         (kOpenThreeMode == OpenThreeMode::AtMostTwo && count <= 2) ||
         (kOpenThreeMode == OpenThreeMode::PvOnly && isPvNode) ||
         (kOpenThreeMode == OpenThreeMode::NonConsecutive && !previousOpenThreeExtension));
    const int ext = (openThreeExtension ||
                     (status == TacticalStatus::ForcedDefense && extensions < kMaxExtensions &&
                      ply < kMaxPly - 4)) ? 1 : 0;

    // Tiered Tactical-First Move Ordering:
    // 1. TT move (10,000,000)
    // 2. Four threats & Open-3 blocks (score >= 3200 -> 500,000 + score)
    // 3. Open-3 attacks & defenses (score >= 2200 -> 200,000 + score)
    // 4. Killer 0 (100,000), Countermove (95,000), Killer 1 (90,000)
    // 5. Quiet moves (score + history)
    // Guarantees tactical moves are ALWAYS searched before quiet killers/history!
    bool ttMoveSeen = false;

    std::array<int, kBoardCells> orderScores{};
    for (int i = 0; i < count; ++i) {
        const std::size_t idx = static_cast<std::size_t>(i);
        const Move m = moves[idx].move;
        const int hScore = moves[idx].score;
        int ord = hScore;
        if (ttMove.isValid() && m == ttMove) {
            ord = 10000000;
            ttMoveSeen = true;
        } else if (hScore >= kFourThreatThreshold) {
            ord = 500000 + hScore;
        } else if (hScore >= kOpenThreeThreshold) {
            ord = 200000 + hScore;
        } else {
            if (m == k0) {
                ord = 100000 + hScore;
            } else if (kEnableCountermoveAndMalus && cm.isValid() && m == cm) {
                ord = 95000 + hScore;
            } else if (m == k1) {
                ord = 90000 + hScore;
            } else {
                ord = hScore + w.history[cIdx][cellIndex(m)];
            }
        }
        orderScores[idx] = ord;
    }

    if (!restrictedReplies && ttMove.isValid() && !ttMoveSeen && !ttDeferredDone &&
        status == TacticalStatus::Normal && count < kBoardCells) {
        const std::size_t idx = static_cast<std::size_t>(count);
        const int hScore = moveGenerator_.heuristicMoveScore(board, ttMove, sideToMove);
        moves[idx] = ScoredMove{ttMove, hScore};
        orderScores[idx] = 10000000;
        ++count;
    }

    const int moveCap = (status == TacticalStatus::ForcedDefense)
                            ? 1
                            : ((depth >= 4) ? 18 : ((depth >= 2) ? 15 : 12));

    for (int i = 0; i < count; ++i) {
        if (checkTimeout(w)) {
            return 0;
        }
        // Incremental selection sort: pick highest-ordered move next.
        int bestIdx = i;
        int bestOrd = orderScores[static_cast<std::size_t>(i)];
        for (int j = i + 1; j < count; ++j) {
            const int candOrd = orderScores[static_cast<std::size_t>(j)];
            if (candOrd > bestOrd) {
                bestOrd = candOrd;
                bestIdx = j;
            }
        }
        if (bestIdx != i) {
            std::swap(moves[static_cast<std::size_t>(i)], moves[static_cast<std::size_t>(bestIdx)]);
            std::swap(orderScores[static_cast<std::size_t>(i)],
                      orderScores[static_cast<std::size_t>(bestIdx)]);
        }

        const ScoredMove sm = moves[static_cast<std::size_t>(i)];
        const Move m = sm.move;
        const bool isFourTactical = (sm.score >= kFourThreatThreshold);
        const bool isOpenThreeTactical = (sm.score >= kOpenThreeThreshold);

        if (ttDeferredDone && m == ttMove) {
            continue;  // already searched before candidate generation
        }

        if (!restrictedReplies && legalTried >= moveCap && !isFourTactical &&
            !isOpenThreeTactical) {
            break;
        }

        // Threat-aware pruning (shallow): vs. an opponent open three, only open-three
        // defenses/counter-attacks (sm.score >= 2200, incl. the `W.BBB.` split-block) and the TT
        // move are searched. `legalTried > 0` guarantees at least one move is always searched.
        if (threatAware && depth <= 2 && legalTried > 0 && !isOpenThreeTactical && m != ttMove) {
            continue;
        }

        if (!restrictedReplies && lazyForbidden && status == TacticalStatus::Normal &&
            m != ttMove && renjuChecker_.isForbidden(board, m, sideToMove)) {
            continue;
        }

        // 100% Sound Instant Win Cutoff (status == Normal means opponent has NO 4 right now):
        // If `m` creates a legal Open Four / White Double Four, OR a White Forbidden-Point Trap,
        // `sideToMove` wins immediately in 3 plies without needing to expand any child nodes!
        if (status == TacticalStatus::Normal && provesInstantWin(m, sm.score, legalTried)) {
            const int winScore = kMateScore - (ply + 3);
            w.pvTable[p][0] = m;
            w.pvLength[p] = 1;
            tt_.store(hashKey, winScore, std::max(depth, 1), TTBound::Exact, m, ply);
            return winScore;
        }

        if (!board.makeMove(m, sideToMove)) {
            continue;
        }
        w.evaluator->onMakeMove(board, m, sideToMove);

        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
            w.pvLength[p + 1U] = 0;
        } else {
            const int nextDepth = depth - 1 + ext;
            if (legalTried == 0) {
                score = -negamax(w, opp, nextDepth, -beta, -alpha, ply + 1, extensions + ext,
                                 true, openThreeExtension);
            } else {
                const bool isCountermove = (kEnableCountermoveAndMalus && cm.isValid() && m == cm);
                const bool canReduce =
                    (!restrictedReplies && legalTried >= 3 && nextDepth >= 2 && ext == 0 &&
                     !isOpenThreeTactical && m != k0 && m != k1 && !isCountermove);
                const int baseReduction =
                    !canReduce ? 0 : ((legalTried >= 8 && nextDepth >= 4 && !isPvNode) ? 2 : 1);
                // Threat-aware extra LMR: non-defending quiet moves while the opponent holds an
                // open three (depth >= 3 only; reducedDepth is kept >= 1).
                const int threatReduction =
                    (canReduce && threatAware && depth >= 3 && !isOpenThreeTactical) ? 2 : 0;
                const int reduction = baseReduction + threatReduction;
                const int reducedDepth =
                    (reduction > 0) ? std::max(1, nextDepth - reduction) : nextDepth;

                score = -negamax(w, opp, reducedDepth, -alpha - 1, -alpha, ply + 1,
                                 extensions + ext, true, openThreeExtension);
                if (!w.timeUp && canReduce && score > alpha) {
                    score = -negamax(w, opp, nextDepth, -alpha - 1, -alpha, ply + 1,
                                     extensions + ext, true, openThreeExtension);
                }
                if (!w.timeUp && score > alpha && score < beta) {
                    score = -negamax(w, opp, nextDepth, -beta, -alpha, ply + 1,
                                     extensions + ext, true, openThreeExtension);
                }
            }
        }

        board.unmakeMove();
        w.evaluator->onUnmakeMove(board, m, sideToMove);

        if (w.timeUp) {
            return 0;
        }

        ++legalTried;

        if (score > bestScore) {
            bestScore = score;
            bestMove = m;

            if (score > alpha) {
                alpha = score;

                w.pvTable[p][0] = m;
                const int childLen = w.pvLength[p + 1U];
                for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                    w.pvTable[p][static_cast<std::size_t>(k + 1)] =
                        w.pvTable[p + 1U][static_cast<std::size_t>(k)];
                }
                w.pvLength[p] = std::min(childLen + 1, kMaxPly);

                if (alpha >= beta) {
                    if (!isOpenThreeTactical) {
                        w.recordKiller(ply, m);
                        w.recordHistory(sideToMove, m, depth);
                        if constexpr (kEnableCountermoveAndMalus) {
                            if (prevMove.isValid()) {
                                w.countermoves[cIdx][cellIndex(prevMove)] = m;
                            }
                            for (int qi = 0; qi < quietCount; ++qi) {
                                w.penalizeHistory(sideToMove,
                                                  quietTried[static_cast<std::size_t>(qi)], depth);
                            }
                        }
                    }
                    break;
                }
            }
        }

        if constexpr (kEnableCountermoveAndMalus) {
            if (!isOpenThreeTactical && quietCount < 32) {
                quietTried[static_cast<std::size_t>(quietCount++)] = m;
            }
        }
    }

    if (legalTried == 0) {
        const std::vector<Move> fallback = moveGenerator_.generate(board, sideToMove);
        if (fallback.empty()) {
            return 0;
        }
        const Move m = fallback.front();
        if (!board.makeMove(m, sideToMove)) {
            return 0;
        }
        w.evaluator->onMakeMove(board, m, sideToMove);
        int score = 0;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - (ply + 1);
        } else {
            score = -negamax(w, opp, depth - 1, -beta, -alpha, ply + 1, extensions);
        }
        board.unmakeMove();
        w.evaluator->onUnmakeMove(board, m, sideToMove);
        if (w.timeUp) {
            return 0;
        }
        bestScore = score;
        bestMove = m;
    }

    if (!w.timeUp) {
        TTBound bound = TTBound::Exact;
        if (bestScore <= origAlpha) {
            bound = TTBound::Upper;
        } else if (bestScore >= beta) {
            bound = TTBound::Lower;
        }
        tt_.store(hashKey, bestScore, depth, bound, bestMove, ply);
    }

    return bestScore;
}

VcfSearchStrategy::RootSearchOutcome VcfSearchStrategy::searchRoot(
    SearchWorker& w, Stone sideToMove, int depth, int alpha, int beta,
    const std::vector<Move>& rootOrder) {
    RootSearchOutcome outcome{};
    outcome.bestMove = rootOrder.front();
    outcome.bestScore = -kInfScore;
    outcome.scoredMoves.reserve(rootOrder.size());

    Board& board = w.board;
    const int origAlpha = alpha;
    const Stone opp = opposite(sideToMove);
    int legalIdx = 0;

    for (std::size_t i = 0; i < rootOrder.size(); ++i) {
        if (checkTimeout(w)) {
            return outcome;
        }
        const Move m = rootOrder[i];
        if (!isLegalMove(board, m, sideToMove)) {
            continue;
        }

        if (!board.makeMove(m, sideToMove)) {
            continue;
        }
        w.evaluator->onMakeMove(board, m, sideToMove);

        ++w.nodes;
        int score = 0;
        bool reSearched = false;
        bool exact = false;
        // depth 1: every root move gets a full (-beta, -origAlpha) window => exact scores.
        const int searchAlpha = (depth == 1) ? origAlpha : alpha;
        if (winChecker_.checkWin(board, m, sideToMove)) {
            score = kMateScore - 1;
            w.pvLength[1] = 0;
            exact = true;
        } else if (legalIdx == 0 || depth == 1) {
            score = -negamax(w, opp, depth - 1, -beta, -searchAlpha, 1, 0);
            exact = (score > searchAlpha && score < beta);
        } else {
            score = -negamax(w, opp, depth - 1, -alpha - 1, -alpha, 1, 0);
            if (!w.timeUp && score > alpha && score < beta) {
                score = -negamax(w, opp, depth - 1, -beta, -alpha, 1, 0);
                reSearched = true;
                exact = (score > alpha && score < beta);
            }
        }

        board.unmakeMove();
        w.evaluator->onUnmakeMove(board, m, sideToMove);

        if (w.timeUp) {
            return outcome;
        }

        if (legalIdx == 0) {
            outcome.firstMoveCompleted = true;
        }
        ++legalIdx;

        outcome.scoredMoves.push_back(ScoredMove{m, score});
        outcome.scoredExact.push_back(exact ? 1U : 0U);
        if (w.rootTrace) {
            w.rootTrace->note(m, static_cast<int>(i), depth, score, exact, reSearched);
        }

        if (score > outcome.bestScore) {
            outcome.bestScore = score;
            outcome.bestMove = m;

            outcome.pv.clear();
            outcome.pv.push_back(m);
            const int childLen = w.pvLength[1];
            for (int k = 0; k < childLen && (k + 1) < kMaxPly; ++k) {
                outcome.pv.push_back(w.pvTable[1][static_cast<std::size_t>(k)]);
            }
        }

        if (score > alpha) {
            alpha = score;
            if (alpha >= beta) {
                break;
            }
        }
    }

    outcome.completedFull = !w.timeUp;

    if (outcome.completedFull && legalIdx > 0) {
        TTBound bound = TTBound::Exact;
        if (outcome.bestScore <= origAlpha) {
            bound = TTBound::Upper;
        } else if (outcome.bestScore >= beta) {
            bound = TTBound::Lower;
        }
        tt_.store(board.hashForSide(sideToMove), outcome.bestScore, depth, bound, outcome.bestMove,
                  0);
    }

    return outcome;
}

void VcfSearchStrategy::runHelperSearch(SearchWorker& w) {
    w.prepareNewTurn();
    w.board = smpJob_.rootBoard;
    w.evaluator->reset(w.board);
    w.hardDeadline = smpJob_.hardDeadline;
    w.maxNodes = smpJob_.maxNodes;
    w.enableVcf = smpJob_.enableVcf;

    const Stone sideToMove = smpJob_.sideToMove;
    const int maxDepth = smpJob_.maxDepth;

    std::vector<Move> localOrder =
        diversifyRootOrder(smpJob_.rootOrder, w.threadId, w.board.zobristHash());
    if (localOrder.empty()) {
        return;
    }

    std::array<int, kBoardCells> prevRootEstimate{};
    std::array<bool, kBoardCells> hasPrevRootEstimate{};

    for (int depth = 1; depth <= maxDepth; ++depth) {
        if (stopSearch_.load(std::memory_order_relaxed) || Clock::now() >= w.hardDeadline) {
            break;
        }
        if (w.maxNodes > 0ULL && sharedNodes_.load(std::memory_order_relaxed) >= w.maxNodes) {
            stopSearch_.store(true, std::memory_order_relaxed);
            break;
        }
        if (shouldHelperSkipDepth(w.threadId, depth, maxDepth)) {
            continue;
        }

        RootSearchOutcome outcome{};
        const bool useAspiration =
            (depth >= 4 && w.completedDepth >= 3 && std::abs(w.bestScore) < kMateThreshold);

        if (!useAspiration) {
            outcome = searchRoot(w, sideToMove, depth, -kInfScore, kInfScore, localOrder);
            if (w.timeUp) {
                if (outcome.bestScore >= kMateThreshold && outcome.bestMove.isValid() &&
                    isLegalMove(w.board, outcome.bestMove, sideToMove)) {
                    w.bestMove = outcome.bestMove;
                    w.bestScore = outcome.bestScore;
                    w.completedDepth = depth;
                    w.hasResult = true;
                    w.bestPv =
                        outcome.pv.empty() ? std::vector<Move>{outcome.bestMove} : outcome.pv;
                }
                break;
            }
        } else {
            int delta = 2500 + (w.threadId % 3) * 500;
            int alpha = std::max(-kInfScore, w.bestScore - delta);
            int beta = std::min(kInfScore, w.bestScore + delta);
            Move provenFailHighMove = kInvalidMove;
            int provenFailHighScore = -kInfScore;
            std::vector<Move> provenFailHighPv;

            while (true) {
                outcome = searchRoot(w, sideToMove, depth, alpha, beta, localOrder);
                if (w.timeUp) {
                    if (outcome.bestScore >= kMateThreshold && outcome.bestMove.isValid() &&
                        isLegalMove(w.board, outcome.bestMove, sideToMove)) {
                        w.bestMove = outcome.bestMove;
                        w.bestScore = outcome.bestScore;
                        w.completedDepth = depth;
                        w.hasResult = true;
                        w.bestPv = outcome.pv.empty() ? std::vector<Move>{outcome.bestMove}
                                                      : outcome.pv;
                    } else if (provenFailHighMove.isValid() &&
                               provenFailHighScore >= kMateThreshold &&
                               isLegalMove(w.board, provenFailHighMove, sideToMove)) {
                        w.bestMove = provenFailHighMove;
                        w.bestScore = provenFailHighScore;
                        w.completedDepth = depth;
                        w.hasResult = true;
                        w.bestPv = provenFailHighPv.empty()
                                       ? std::vector<Move>{provenFailHighMove}
                                       : provenFailHighPv;
                    }
                    break;
                }

                if (outcome.bestScore >= beta && outcome.bestMove.isValid() &&
                    isLegalMove(w.board, outcome.bestMove, sideToMove)) {
                    provenFailHighMove = outcome.bestMove;
                    provenFailHighScore = outcome.bestScore;
                    provenFailHighPv = outcome.pv;
                    const auto fhIt =
                        std::find(localOrder.begin(), localOrder.end(), outcome.bestMove);
                    if (fhIt != localOrder.end()) {
                        std::rotate(localOrder.begin(), fhIt, fhIt + 1);
                    }
                }

                if (outcome.bestScore <= alpha && alpha > -kInfScore) {
                    if (outcome.bestScore <= -kMateThreshold) {
                        alpha = -kInfScore;
                    } else {
                        delta *= 4;
                        if (delta >= 50000) {
                            alpha = -kInfScore;
                            beta = kInfScore;
                        } else {
                            alpha = std::max(-kInfScore, w.bestScore - delta);
                        }
                    }
                } else if (outcome.bestScore >= beta && beta < kInfScore) {
                    if (outcome.bestScore >= kMateThreshold) {
                        beta = kInfScore;
                    } else {
                        delta *= 4;
                        if (delta >= 50000) {
                            alpha = -kInfScore;
                            beta = kInfScore;
                        } else {
                            beta = std::min(kInfScore, w.bestScore + delta);
                        }
                    }
                } else {
                    break;
                }
            }

            if (w.timeUp) {
                break;
            }
        }

        if (outcome.completedFull && outcome.bestMove.isValid() &&
            isLegalMove(w.board, outcome.bestMove, sideToMove)) {
            w.bestMove = outcome.bestMove;
            w.bestScore = outcome.bestScore;
            w.completedDepth = depth;
            w.hasResult = true;
            if (!outcome.pv.empty()) {
                w.bestPv = outcome.pv;
            } else {
                w.bestPv = {outcome.bestMove};
            }

            if (!outcome.scoredMoves.empty()) {
                std::vector<ScoredMove> sorted;
                std::vector<ScoredMove> exactSorted;
                sorted.reserve(outcome.scoredMoves.size());
                for (std::size_t si = 0; si < outcome.scoredMoves.size(); ++si) {
                    ScoredMove sm = outcome.scoredMoves[si];
                    const bool isExact =
                        (si < outcome.scoredExact.size()) && (outcome.scoredExact[si] != 0U);
                    const std::size_t ci = cellIndex(sm.move);
                    if (isExact || sm.move == w.bestMove) {
                        prevRootEstimate[ci] = sm.score;
                        hasPrevRootEstimate[ci] = true;
                        exactSorted.push_back(sm);
                    } else if (hasPrevRootEstimate[ci]) {
                        sm.score = std::min(sm.score, prevRootEstimate[ci]);
                        prevRootEstimate[ci] = sm.score;
                    } else {
                        prevRootEstimate[ci] = sm.score;
                        hasPrevRootEstimate[ci] = true;
                    }
                    sorted.push_back(sm);
                }
                std::stable_sort(sorted.begin(), sorted.end(),
                                 [](const ScoredMove& a, const ScoredMove& b) {
                                     return a.score > b.score;
                                 });
                std::stable_sort(exactSorted.begin(), exactSorted.end(),
                                 [](const ScoredMove& a, const ScoredMove& b) {
                                     return a.score > b.score;
                                 });
                const std::size_t topN = std::min<std::size_t>(sorted.size(), 5U);
                w.topMoves.assign(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(topN));

                std::vector<Move> nextOrder;
                nextOrder.reserve(localOrder.size());
                nextOrder.push_back(w.bestMove);
                for (const ScoredMove& sm : exactSorted) {
                    if (sm.move != w.bestMove) {
                        nextOrder.push_back(sm.move);
                    }
                }
                for (const Move m : localOrder) {
                    if (std::find(nextOrder.begin(), nextOrder.end(), m) == nextOrder.end()) {
                        nextOrder.push_back(m);
                    }
                }
                localOrder = std::move(nextOrder);
            }
        }

        if (w.hasResult &&
            (w.bestScore >= kMateThreshold || (w.bestScore <= -kMateThreshold && depth >= 4))) {
            break;
        }
    }
}

VcfSearchStrategy::OpponentProofResult VcfSearchStrategy::proveOpponentWinAfterMove(
    Board& board, Stone sideToMove, Move m, bool checkVcf, bool checkVct, int vcfMaxPlies,
    std::uint64_t vcfMaxNodes, int vctMaxPlies, int vctMaxDepth, std::uint64_t vctMaxNodes,
    TimePoint deadline, const std::vector<Move>& oppHints, bool checkPassVcfOnOurTurn) {
    OpponentProofResult res{};
    if (!isLegalMove(board, m, sideToMove)) {
        return res;
    }

    VcfSearcher& vcfSearcher = mainWorker_.vcfSearcher;
    const Stone opp = opposite(sideToMove);
    const Stone forbiddenStone = renjuChecker_.ruleConfig().forbiddenStone;
    const bool ownIsFbd = (sideToMove == forbiddenStone);
    const bool oppIsFbd = (opp == forbiddenStone);

    int madeMoves = 0;
    auto unwind = [&]() noexcept {
        while (madeMoves > 0) {
            board.unmakeMove();
            --madeMoves;
        }
    };

    const MoveThreatInfo initialInfo =
        VcfSearcher::analyzeMoveThreats(board, m, sideToMove, ownIsFbd);
    if (!board.makeMove(m, sideToMove)) {
        return res;
    }
    ++madeMoves;

    if (initialInfo.isImmediateWin || winChecker_.checkWin(board, m, sideToMove)) {
        res.provenWin = true;
        unwind();
        return res;
    }

    Move oppImm = kInvalidMove;
    if (vcfSearcher.hasImmediateWin(board, opp, oppImm)) {
        res.provenLoss = true;
        res.isVcf = true;
        res.proofPlies = 1;
        res.nodes = 1ULL;
        if (oppImm.isValid()) {
            res.oppPv = {oppImm};
        }
        unwind();
        return res;
    }

    if (initialInfo.threatCount >= 2) {
        // Unstoppable open-4 / double-4 (opponent has no immediate five).
        res.provenWin = true;
        unwind();
        return res;
    }

    int chainPlies = 0;
    if (initialInfo.threatCount == 1) {
        // Follow any forced single-four exchange cleanly before deciding whose free turn it is.
        Move forcedOppBlock = initialInfo.threats[0];
        bool reachedOppFreeTurn = false;
        constexpr int kMaxForcedPairs = 3;
        for (int pair = 0; pair < kMaxForcedPairs; ++pair) {
            if (!forcedOppBlock.isValid() || !board.isEmpty(forcedOppBlock)) {
                unwind();
                return res;
            }
            if (oppIsFbd && renjuChecker_.isForbidden(board, forcedOppBlock, opp)) {
                // White forbidden-point trap: opponent has no legal block.
                res.provenWin = true;
                unwind();
                return res;
            }

            const MoveThreatInfo oppBlockInfo =
                VcfSearcher::analyzeMoveThreats(board, forcedOppBlock, opp, oppIsFbd);
            if (!board.makeMove(forcedOppBlock, opp)) {
                unwind();
                return res;
            }
            ++madeMoves;
            ++chainPlies;

            if (oppBlockInfo.isImmediateWin || winChecker_.checkWin(board, forcedOppBlock, opp)) {
                res.provenLoss = true;
                res.isVcf = true;
                res.proofPlies = chainPlies;
                res.nodes = 1ULL;
                res.oppPv = {forcedOppBlock};
                unwind();
                return res;
            }

            Move ownImm = kInvalidMove;
            if (vcfSearcher.hasImmediateWin(board, sideToMove, ownImm)) {
                res.provenWin = true;
                unwind();
                return res;
            }

            if (oppBlockInfo.threatCount >= 2) {
                // Opponent's forced block makes an unstoppable open-4 / double-4.
                res.provenLoss = true;
                res.isVcf = true;
                res.proofPlies = chainPlies + 2;
                res.nodes = 1ULL;
                res.oppPv = {forcedOppBlock};
                unwind();
                return res;
            }

            if (oppBlockInfo.threatCount == 0) {
                // It is now OUR free turn; do not unsoundly assume we pass to opponent.
                res.endedOnOurTurn = true;
                if (checkPassVcfOnOurTurn && checkVcf && Clock::now() < deadline) {
                    VcfLimits cfLim{};
                    cfLim.maxPlies = vcfMaxPlies;
                    cfLim.deadline = deadline;
                    cfLim.maxNodes = vcfMaxNodes;
                    const VcfResult cfVcf = vcfSearcher.findWinningVcfInPlace(board, opp, cfLim);
                    res.nodes += cfVcf.nodes;
                    res.oppStillHasVcfAfterChain = cfVcf.found;
                }
                unwind();
                return res;
            }

            // Opponent's block created a single four: our block is forced.
            const Move forcedOwnBlock = oppBlockInfo.threats[0];
            if (!forcedOwnBlock.isValid() || !board.isEmpty(forcedOwnBlock)) {
                unwind();
                return res;
            }
            if (ownIsFbd && renjuChecker_.isForbidden(board, forcedOwnBlock, sideToMove)) {
                res.provenLoss = true;
                res.isVcf = true;
                res.proofPlies = chainPlies + 2;
                res.nodes = 1ULL;
                res.oppPv = {forcedOppBlock};
                unwind();
                return res;
            }

            const MoveThreatInfo ownBlockInfo =
                VcfSearcher::analyzeMoveThreats(board, forcedOwnBlock, sideToMove, ownIsFbd);
            if (!board.makeMove(forcedOwnBlock, sideToMove)) {
                unwind();
                return res;
            }
            ++madeMoves;
            ++chainPlies;

            if (ownBlockInfo.isImmediateWin ||
                winChecker_.checkWin(board, forcedOwnBlock, sideToMove)) {
                res.provenWin = true;
                unwind();
                return res;
            }
            if (vcfSearcher.hasImmediateWin(board, opp, oppImm)) {
                res.provenLoss = true;
                res.isVcf = true;
                res.proofPlies = chainPlies + 1;
                res.nodes = 1ULL;
                res.oppPv = {forcedOppBlock};
                unwind();
                return res;
            }
            if (ownBlockInfo.threatCount >= 2) {
                res.provenWin = true;
                unwind();
                return res;
            }
            if (ownBlockInfo.threatCount == 0) {
                reachedOppFreeTurn = true;
                break;
            }
            forcedOppBlock = ownBlockInfo.threats[0];
        }
        if (!reachedOppFreeTurn) {
            // Forced exchange exceeded depth bound without resolving; treat as unproven.
            unwind();
            return res;
        }
    }

    // It is now strictly the opponent's free turn (neither side holds an immediate five).
    if (checkVcf && Clock::now() < deadline) {
        VcfLimits vcfLim{};
        vcfLim.maxPlies = vcfMaxPlies;
        vcfLim.deadline = deadline;
        vcfLim.maxNodes = vcfMaxNodes;

        const VcfResult vcfRes = vcfSearcher.findWinningVcfInPlace(board, opp, vcfLim);
        res.nodes += vcfRes.nodes;
        if (vcfRes.found) {
            const int pvLen = std::max(1, static_cast<int>(vcfRes.pv.size()));
            const int extra = (vcfRes.finalThreatCount > 0) ? 2 : 0;
            res.provenLoss = true;
            res.isVcf = true;
            res.proofPlies = chainPlies + pvLen + extra;
            res.oppPv = vcfRes.pv;
            unwind();
            return res;
        }
        if (vcfRes.timedOut || vcfRes.nodeLimitHit) {
            res.aborted = true;
        }
    }

    if (checkVct && Clock::now() < deadline) {
        VcfLimits vctLim{};
        vctLim.maxPlies = vctMaxPlies;
        vctLim.maxVctDepth = vctMaxDepth;
        vctLim.deadline = deadline;
        vctLim.maxNodes = vctMaxNodes;

        const VcfResult vctRes = vcfSearcher.findWinningVctInPlace(board, opp, oppHints, vctLim);
        res.nodes += vctRes.nodes;
        if (vctRes.found) {
            const int pvLen = std::max(3, static_cast<int>(vctRes.pv.size()));
            res.provenLoss = true;
            res.isVcf = false;
            res.proofPlies = chainPlies + pvLen + 2;
            res.oppPv = vctRes.pv;
            unwind();
            return res;
        }
        if (vctRes.timedOut || vctRes.nodeLimitHit) {
            res.aborted = true;
        }
    }

    unwind();
    return res;
}

SearchResult VcfSearchStrategy::chooseMove(const Board& board, Stone sideToMove,
                                           const SearchContext& ctx) {
    stopPonder();
    SearchResult result{};
    result.stats.turn = ctx.turnNumber;
    result.stats.depth = 1;
    result.stats.vcf = false;
    result.stats.ttHitRate = 0.0;

    timeManager_.startTurn(ctx);
    const TimePoint startPoint = timeManager_.startPoint();

    const int requestedThreads = (ctx.threads > 0) ? ctx.threads : defaultThreadCount();
    activeThreads_ = std::clamp(requestedThreads, 1, 64);
    // Lazily create the persistent worker pool once at game start (0 threads spawned if threads==1).
    ensureThreadPool(activeThreads_);

    if (!ponderAdvancedGeneration_) {
        tt_.newGeneration();
    }
    ponderAdvancedGeneration_ = false;
    tt_.resetStats();
    mainWorker_.prepareNewTurn();
    const TimePoint turnHardDeadline =
        ctx.useTimeLimit ? timeManager_.hardDeadline() : TimePoint::max();
    mainWorker_.hardDeadline = turnHardDeadline;
    mainWorker_.maxNodes = ctx.maxNodes;
    mainWorker_.enableVcf = ctx.enableVcf;
    mainWorker_.rootTrace = ctx.rootTrace;
    stopSearch_.store(false, std::memory_order_relaxed);
    sharedNodes_.store(0ULL, std::memory_order_relaxed);

    // 0. Deterministic Opening Book (D4-symmetric OpeningBook; disabled by --no-book).
    const Move openingMove =
        ctx.enableBook ? chooseOpeningMove(board, sideToMove) : kInvalidMove;
    if (openingMove.isValid()) {
        result.move = openingMove;
        result.stats.candidates = 1;
        result.stats.depth = 1;
        result.stats.nodes = 1ULL;
        result.stats.score = 0;
        result.stats.pv = {openingMove};
        result.stats.topMoves = {ScoredMove{openingMove, 0}};
        if (ctx.rootTrace) ctx.rootTrace->shortcut = "book";
        result.stats.timeMs = computeElapsedMs(startPoint);
        result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
        return result;
    }

    // 1. Candidate Generation & Single-Candidate / Immediate-Win Shortcut.
    const std::vector<Move> candidates = moveGenerator_.generate(board, sideToMove);
    result.stats.candidates = static_cast<int>(candidates.size());
    if (ctx.rootTrace) ctx.rootTrace->generated = candidates;

    if (candidates.empty()) {
        result.move = kInvalidMove;
        return result;
    }

    Board& work = mainWorker_.board;
    work = board;
    mainWorker_.evaluator->reset(work);

    const bool hasImmediateWin = winChecker_.wouldWin(work, candidates.front(), sideToMove);
    const Stone oppStone = opposite(sideToMove);

    // Human-like mistake at low strength: probabilistic missed block of opponent's 4-in-a-row.
    // Immediate 5-in-a-row is NEVER missed, and forbidden moves are NEVER played.
    if (!hasImmediateWin && ctx.missFourBlockProb > 0.0 && board.moveCount() > 0 &&
        winChecker_.wouldWin(work, candidates.front(), oppStone)) {
        std::uint64_t rngState =
            makeTurnRngState(ctx.seed, work.hashForSide(sideToMove), ctx.turnNumber);
        if (nextUniform01(rngState) < ctx.missFourBlockProb) {
            std::vector<ScoredMove> altPool;
            altPool.reserve(32U);
            for (int r = 0; r < Board::kSize; ++r) {
                std::uint16_t bits =
                    static_cast<std::uint16_t>(work.emptyRowMask(r) & work.dist2RowMask(r));
                while (bits != 0U) {
                    const int c = std::countr_zero(bits);
                    bits = static_cast<std::uint16_t>(bits & (bits - 1U));
                    const Move m{r, c};
                    if (std::find(candidates.begin(), candidates.end(), m) != candidates.end()) {
                        continue;
                    }
                    if (!isLegalMove(work, m, sideToMove)) {
                        continue;
                    }
                    altPool.push_back(
                        ScoredMove{m, moveGenerator_.heuristicMoveScore(work, m, sideToMove)});
                }
            }
            if (!altPool.empty()) {
                std::stable_sort(altPool.begin(), altPool.end(),
                                 [](const ScoredMove& a, const ScoredMove& b) {
                                     return a.score > b.score;
                                 });
                const std::size_t maxAlt =
                    static_cast<std::size_t>(std::max(ctx.rootTopK, 4));
                if (altPool.size() > maxAlt) {
                    altPool.resize(maxAlt);
                }
                const std::size_t picked =
                    sampleSoftmaxIndex(altPool, std::max(ctx.rootTemp, 500.0), rngState);
                const Move m = altPool[picked].move;
                work.makeMove(m, sideToMove);
                mainWorker_.evaluator->onMakeMove(work, m, sideToMove);
                const int score = -mainWorker_.evaluator->evaluateCurrent(oppStone);
                work.unmakeMove();
                mainWorker_.evaluator->onUnmakeMove(work, m, sideToMove);

                result.move = m;
                result.stats.depth = 1;
                result.stats.nodes = 1ULL;
                result.stats.score = score;
                result.stats.pv = {m};
                result.stats.topMoves = {ScoredMove{m, score}};
                result.stats.ttHitRate = tt_.hitRate();
                result.stats.timeMs = computeElapsedMs(startPoint);
                result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
                return result;
            }
        }
    }

    if (candidates.size() == 1U || hasImmediateWin) {
        const Move m = candidates.front();
        work.makeMove(m, sideToMove);
        mainWorker_.evaluator->onMakeMove(work, m, sideToMove);
        int score = 0;
        if (winChecker_.checkWin(work, m, sideToMove)) {
            score = kMateScore - 1;
        } else {
            score = -mainWorker_.evaluator->evaluateCurrent(opposite(sideToMove));
        }
        work.unmakeMove();
        mainWorker_.evaluator->onUnmakeMove(work, m, sideToMove);

        result.move = m;
        result.stats.depth = 1;
        result.stats.nodes = 1ULL;
        result.stats.score = score;
        result.stats.pv = {m};
        result.stats.topMoves = {ScoredMove{m, score}};
        if (ctx.rootTrace) ctx.rootTrace->shortcut = "single_or_immediate_win";
        result.stats.ttHitRate = tt_.hitRate();
        result.stats.timeMs = computeElapsedMs(startPoint);
        result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
        return result;
    }

    // 2. Integrated Attack + Defense VCF/VCT + Root Safety Budget, with Post-Verification Reserve.
    const auto turnBudgetMs = std::max<std::int64_t>(
        0, std::chrono::duration_cast<std::chrono::milliseconds>(
               timeManager_.hardDeadline() - startPoint).count());
    const int postVerifyReserveMs =
        (kEnablePostVerification && mainWorker_.enableVcf)
            ? ((turnBudgetMs >= 1000)
                   ? std::min<int>(kPostVerifyReserveMs, static_cast<int>(turnBudgetMs / 4))
                   : ((turnBudgetMs >= 300) ? static_cast<int>(turnBudgetMs / 5) : 0))
            : 0;
    const TimePoint searchHardDeadline =
        (postVerifyReserveMs > 0)
            ? std::max(startPoint + std::chrono::milliseconds(1),
                       turnHardDeadline - std::chrono::milliseconds(postVerifyReserveMs))
            : turnHardDeadline;
    const TimePoint postVerifyDeadline =
        (turnBudgetMs > kHardSafetyGuardMs)
            ? (turnHardDeadline - std::chrono::milliseconds(kHardSafetyGuardMs))
            : turnHardDeadline;

    // Reserve a small join cushion when running multi-threaded ID so all helpers join cleanly
    // before the hard deadline.
    const std::int64_t smpJoinGuardMs =
        (activeThreads_ > 1)
            ? ((postVerifyReserveMs > 0) ? 5 : std::min<std::int64_t>(15, turnBudgetMs / 10))
            : 0;
    const TimePoint idHardDeadline =
        (smpJoinGuardMs > 0)
            ? std::max(startPoint + std::chrono::milliseconds(1),
                       searchHardDeadline - std::chrono::milliseconds(smpJoinGuardMs))
            : searchHardDeadline;

    mainWorker_.hardDeadline = idHardDeadline;
    const TimePoint softDeadline = std::min(timeManager_.currentSoftDeadline(), idHardDeadline);
    auto stageDeadline = [&](TimePoint end, TimePoint start, std::int64_t ms) noexcept {
        return ctx.useTimeLimit ? std::min(end, start + std::chrono::milliseconds(ms)) : end;
    };

    const std::int64_t totalVcfBudgetMs =
        mainWorker_.enableVcf
            ? std::min<std::int64_t>(turnBudgetMs / 4, static_cast<std::int64_t>(kMaxVcfBudgetMs))
            : 0;
    const TimePoint vcfStart = Clock::now();
    const TimePoint vcfDeadline = stageDeadline(searchHardDeadline, vcfStart, totalVcfBudgetMs);
    auto capStageNodes = [&](std::uint64_t defaultCap) noexcept -> std::uint64_t {
        if (mainWorker_.maxNodes == 0ULL) {
            return defaultCap;
        }
        const std::uint64_t quarter = std::max<std::uint64_t>(500ULL, mainWorker_.maxNodes / 4ULL);
        return std::min(defaultCap, quarter);
    };

    VcfSearcher& mainVcf = mainWorker_.vcfSearcher;

    // 2a. Attack VCF (up to min(250ms, 65% of VCF budget)).
    if (totalVcfBudgetMs > 0 && vcfStart < vcfDeadline) {
        const std::int64_t attackBudgetMs = std::min<std::int64_t>(
            static_cast<std::int64_t>(kAttackVcfCapMs),
            std::max<std::int64_t>(1, (totalVcfBudgetMs * 65) / 100));
        VcfLimits attackLimits{};
        attackLimits.maxPlies = kAttackVcfMaxPlies;
        attackLimits.deadline = stageDeadline(vcfDeadline, vcfStart, attackBudgetMs);
        attackLimits.maxNodes = capStageNodes(160000ULL);

        const VcfResult attackVcf =
            mainVcf.findWinningVcfInPlace(work, sideToMove, attackLimits);
        mainWorker_.nodes += attackVcf.nodes;

        if (attackVcf.found && attackVcf.firstMove.isValid() &&
            isLegalMove(work, attackVcf.firstMove, sideToMove)) {
            const int pvLen = std::max(1, static_cast<int>(attackVcf.pv.size()));
            const int matePlies = pvLen + ((attackVcf.finalThreatCount > 0) ? 2 : 0);
            const int vcfScore = kMateScore - matePlies;

            result.move = attackVcf.firstMove;
            result.stats.vcf = true;
            result.stats.depth = pvLen;
            result.stats.nodes = std::max<std::uint64_t>(mainWorker_.nodes, 1ULL);
            result.stats.score = vcfScore;
            result.stats.pv = attackVcf.pv;
            result.stats.topMoves = {ScoredMove{attackVcf.firstMove, vcfScore}};
            if (ctx.rootTrace) ctx.rootTrace->shortcut = "attack_vcf";
            result.stats.ttHitRate = tt_.hitRate();
            result.stats.timeMs = computeElapsedMs(startPoint);
            result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
            return result;
        }
    }

    // Build initial rootOrder (up to kMaxRootMoves).
    const std::size_t rootCount =
        std::min<std::size_t>(candidates.size(), static_cast<std::size_t>(kMaxRootMoves));
    std::vector<Move> rootOrder(candidates.begin(),
                                candidates.begin() + static_cast<std::ptrdiff_t>(rootCount));

    const Stone opp = opposite(sideToMove);
    std::vector<Move> oppCandidatesCache;
    auto ensureOppCandidates = [&]() -> const std::vector<Move>& {
        if (oppCandidatesCache.empty()) {
            oppCandidatesCache = moveGenerator_.generate(work, opp);
        }
        return oppCandidatesCache;
    };

    // 2b. Pass-Threat Detection (1x at root: does opponent have VCF or VCT if we pass?).
    bool opponentHadVcf = false;
    bool opponentHadVct = false;
    std::vector<Move> oppProofPv;
    std::vector<Move> urgentDefenseMoves;
    std::array<ProofLossInfo, kBoardCells> rootProvenLoss{};

    if (totalVcfBudgetMs > 0 && Clock::now() < vcfDeadline) {
        VcfLimits defVcfLimits{};
        defVcfLimits.maxPlies = kDefenseVcfMaxPlies;
        defVcfLimits.deadline = vcfDeadline;
        defVcfLimits.maxNodes = capStageNodes(60000ULL);

        const OpponentVcfAnalysis oppVcf =
            mainVcf.analyzeOpponentVcf(work, sideToMove, defVcfLimits);
        mainWorker_.nodes += oppVcf.nodes;

        if (oppVcf.opponentHasVcf) {
            opponentHadVcf = true;
            oppProofPv = oppVcf.opponentPv;
            urgentDefenseMoves = oppVcf.urgentDefenseMoves;
        }
    }

    if constexpr (kEnableDefenseVct) {
        if (!opponentHadVcf && totalVcfBudgetMs > 0) {
            const TimePoint defVctStart = Clock::now();
            if (defVctStart < vcfDeadline) {
                VcfLimits defVctLimits{};
                defVctLimits.maxPlies = 10;
                defVctLimits.maxVctDepth = kPassThreatVctDepth;
                defVctLimits.deadline = stageDeadline(vcfDeadline, defVctStart, kPassThreatVctCapMs);
                defVctLimits.maxNodes = capStageNodes(kPassThreatVctMaxNodes);

                const OpponentVcfAnalysis oppVct = mainVcf.analyzeOpponentVct(
                    work, sideToMove, ensureOppCandidates(), defVctLimits);
                mainWorker_.nodes += oppVct.nodes;

                if (oppVct.opponentHasVcf) {
                    opponentHadVct = true;
                    oppProofPv = oppVct.opponentPv;
                    urgentDefenseMoves = oppVct.urgentDefenseMoves;
                }
            }
        }
    }

    // 2c. Multi-Step Attack VCT (when opponent has no immediate VCF).
    if (!opponentHadVcf && totalVcfBudgetMs > 0) {
        const TimePoint vctStart = Clock::now();
        if (vctStart < vcfDeadline) {
            VcfLimits vctLimits{};
            vctLimits.maxPlies = 10;
            vctLimits.deadline = stageDeadline(vcfDeadline, vctStart, kAttackVctCapMs);
            vctLimits.maxNodes = capStageNodes(35000ULL);

            const VcfResult attackVct =
                mainVcf.findWinningVctInPlace(work, sideToMove, rootOrder, vctLimits);
            mainWorker_.nodes += attackVct.nodes;

            if (attackVct.found && attackVct.firstMove.isValid() &&
                isLegalMove(work, attackVct.firstMove, sideToMove)) {
                const int pvLen = std::max(3, static_cast<int>(attackVct.pv.size()));
                const int vctScore = kMateScore - (pvLen + 2);

                result.move = attackVct.firstMove;
                result.stats.vcf = true;
                result.stats.depth = pvLen;
                result.stats.nodes = std::max<std::uint64_t>(mainWorker_.nodes, 1ULL);
                result.stats.score = vctScore;
                result.stats.pv = attackVct.pv;
                result.stats.topMoves = {ScoredMove{attackVct.firstMove, vctScore}};
                if (ctx.rootTrace) ctx.rootTrace->shortcut = "attack_vct";
                result.stats.ttHitRate = tt_.hitRate();
                result.stats.timeMs = computeElapsedMs(startPoint);
                result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);
                return result;
            }
        }
    }

    // Build opponent VCT hint list (proof PV squares first, then generated opponent candidates).
    std::vector<Move> oppVctHints;
    auto buildOppVctHints = [&]() {
        if (!oppVctHints.empty()) {
            return;
        }
        const auto& oppCands = ensureOppCandidates();
        oppVctHints.reserve(oppProofPv.size() + oppCands.size());
        for (const Move m : oppProofPv) {
            if (std::find(oppVctHints.begin(), oppVctHints.end(), m) == oppVctHints.end()) {
                oppVctHints.push_back(m);
            }
        }
        for (const Move m : oppCands) {
            if (std::find(oppVctHints.begin(), oppVctHints.end(), m) == oppVctHints.end()) {
                oppVctHints.push_back(m);
            }
        }
    };

    // 2d. Root Candidate Safety Filter: gated on pass-threat (VCF/VCT) unless gating is disabled.
    const bool hasPassThreat = (opponentHadVcf || opponentHadVct);
    const bool runRootSafety = kEnableRootSafetyFilter && totalVcfBudgetMs > 0 &&
                               (hasPassThreat || !kEnablePassThreatGating);

    if (runRootSafety && Clock::now() < vcfDeadline) {
        const TimePoint safetyStart = Clock::now();
        const TimePoint safetyDeadline = stageDeadline(vcfDeadline, safetyStart, kRootSafetyBudgetMs);

        std::vector<Move> verifyList;
        verifyList.reserve(rootOrder.size() + urgentDefenseMoves.size() + 8U);

        auto appendLegalUnique = [&](Move m, std::vector<Move>& dst) {
            if (isLegalMove(work, m, sideToMove) &&
                std::find(dst.begin(), dst.end(), m) == dst.end()) {
                dst.push_back(m);
            }
        };

        for (const Move m : oppProofPv) {
            appendLegalUnique(m, verifyList);
        }
        for (const Move m : urgentDefenseMoves) {
            appendLegalUnique(m, verifyList);
        }
        if (!hasPassThreat) {
            const std::vector<Move> ownFours =
                mainVcf.collectFourCreatingMoves(work, sideToMove);
            for (const Move m : ownFours) {
                appendLegalUnique(m, verifyList);
            }
        }
        for (const Move m : rootOrder) {
            appendLegalUnique(m, verifyList);
        }

        std::vector<Move> pass1Survivors;
        std::vector<Move> counterFourFallback;
        std::array<bool, kBoardCells> isProvenWinMove{};
        std::array<bool, kBoardCells> isCounterFourMove{};
        pass1Survivors.reserve(verifyList.size());

        // Pass 1: Fast VCF safety check across all candidates in verifyList.
        for (const Move m : verifyList) {
            if (Clock::now() >= safetyDeadline) {
                pass1Survivors.push_back(m);
                continue;
            }

            const OpponentProofResult proof = proveOpponentWinAfterMove(
                work, sideToMove, m, /*checkVcf=*/true, /*checkVct=*/false, 18,
                capStageNodes(kRootSafetyVcfMaxNodes), 0, 0, 0ULL, safetyDeadline, oppVctHints,
                /*checkPassVcfOnOurTurn=*/opponentHadVcf);
            mainWorker_.nodes += proof.nodes;

            if (proof.provenWin) {
                isProvenWinMove[cellIndex(m)] = true;
                pass1Survivors.push_back(m);
                continue;
            }
            if (proof.provenLoss) {
                rootProvenLoss[cellIndex(m)] = ProofLossInfo{true, proof.proofPlies, proof.nodes};
                continue;
            }
            if (proof.endedOnOurTurn) {
                isCounterFourMove[cellIndex(m)] = true;
                if (opponentHadVcf && proof.oppStillHasVcfAfterChain) {
                    counterFourFallback.push_back(m);
                    continue;
                }
            }

            pass1Survivors.push_back(m);
        }

        auto isUrgentMove = [&](Move m) noexcept -> bool {
            return std::find(urgentDefenseMoves.begin(), urgentDefenseMoves.end(), m) !=
                   urgentDefenseMoves.end();
        };
        std::stable_sort(pass1Survivors.begin(), pass1Survivors.end(), [&](Move a, Move b) {
            const bool aWin = isProvenWinMove[cellIndex(a)];
            const bool bWin = isProvenWinMove[cellIndex(b)];
            if (aWin != bWin) {
                return aWin;
            }
            const int scoreA = moveGenerator_.heuristicMoveScore(work, a, sideToMove) +
                               (isUrgentMove(a) ? 5000 : 0);
            const int scoreB = moveGenerator_.heuristicMoveScore(work, b, sideToMove) +
                               (isUrgentMove(b) ? 5000 : 0);
            return scoreA > scoreB;
        });

        // Pass 2: VCT safety check on Pass-1 survivors.
        std::vector<Move> safeMoves;
        std::vector<Move> untestedMoves;
        safeMoves.reserve(pass1Survivors.size());

        if (!pass1Survivors.empty() && Clock::now() < safetyDeadline) {
            buildOppVctHints();
        }

        int totalToVctCheck = 0;
        for (const Move m : pass1Survivors) {
            if (!isProvenWinMove[cellIndex(m)] && !isCounterFourMove[cellIndex(m)]) {
                ++totalToVctCheck;
            }
        }
        const int plannedVctChecks = std::min(totalToVctCheck, kRootSafetyMaxVctCandidates);

        int vctChecked = 0;
        for (const Move m : pass1Survivors) {
            if (isProvenWinMove[cellIndex(m)] || isCounterFourMove[cellIndex(m)]) {
                safeMoves.push_back(m);
                continue;
            }
            if (vctChecked >= kRootSafetyMaxVctCandidates || Clock::now() >= safetyDeadline) {
                untestedMoves.push_back(m);
                continue;
            }

            TimePoint candDeadline = safetyDeadline;
            if (ctx.useTimeLimit) {
                const int remSafetyMs = computeRemainingMs(safetyDeadline);
                const int slotsLeft = std::max(1, plannedVctChecks - vctChecked);
                const int perCandMs =
                    std::min(remSafetyMs, std::max(kRootSafetyPerMoveMs, remSafetyMs / slotsLeft));
                candDeadline = stageDeadline(safetyDeadline, Clock::now(), perCandMs);
            }
            const OpponentProofResult proof = proveOpponentWinAfterMove(
                work, sideToMove, m, /*checkVcf=*/false, /*checkVct=*/true, 0, 0ULL, 10,
                kRootSafetyVctDepth, capStageNodes(kRootSafetyVctMaxNodes), candDeadline,
                oppVctHints);
            mainWorker_.nodes += proof.nodes;
            ++vctChecked;

            if (proof.provenLoss) {
                rootProvenLoss[cellIndex(m)] = ProofLossInfo{true, proof.proofPlies, proof.nodes};
            } else {
                safeMoves.push_back(m);
            }
        }

        for (const Move m : untestedMoves) {
            safeMoves.push_back(m);
        }

        if (!safeMoves.empty()) {
            if (safeMoves.size() > static_cast<std::size_t>(kMaxRootMoves)) {
                safeMoves.resize(static_cast<std::size_t>(kMaxRootMoves));
            }
            rootOrder = std::move(safeMoves);
        } else if (!counterFourFallback.empty()) {
            if (counterFourFallback.size() > static_cast<std::size_t>(kMaxRootMoves)) {
                counterFourFallback.resize(static_cast<std::size_t>(kMaxRootMoves));
            }
            rootOrder = std::move(counterFourFallback);
        } else if (!verifyList.empty()) {
            std::stable_sort(verifyList.begin(), verifyList.end(), [&](Move a, Move b) {
                const ProofLossInfo& la = rootProvenLoss[cellIndex(a)];
                const ProofLossInfo& lb = rootProvenLoss[cellIndex(b)];
                if (la.proofPlies != lb.proofPlies) {
                    return la.proofPlies > lb.proofPlies;
                }
                if (la.nodes != lb.nodes) {
                    return la.nodes > lb.nodes;
                }
                return moveGenerator_.heuristicMoveScore(work, a, sideToMove) >
                       moveGenerator_.heuristicMoveScore(work, b, sideToMove);
            });
            if (verifyList.size() > static_cast<std::size_t>(kMaxRootMoves)) {
                verifyList.resize(static_cast<std::size_t>(kMaxRootMoves));
            }
            rootOrder = std::move(verifyList);
        }
    } else if (hasPassThreat && !urgentDefenseMoves.empty()) {
        std::vector<Move> promoted;
        promoted.reserve(rootOrder.size() + urgentDefenseMoves.size());
        for (const Move m : urgentDefenseMoves) {
            if (isLegalMove(work, m, sideToMove) &&
                std::find(promoted.begin(), promoted.end(), m) == promoted.end()) {
                promoted.push_back(m);
            }
        }
        for (const Move m : rootOrder) {
            if (std::find(promoted.begin(), promoted.end(), m) == promoted.end()) {
                promoted.push_back(m);
            }
        }
        if (promoted.size() > static_cast<std::size_t>(kMaxRootMoves)) {
            promoted.resize(static_cast<std::size_t>(kMaxRootMoves));
        }
        if (!promoted.empty()) {
            rootOrder = std::move(promoted);
        }
    }

    // If Root Safety Filter narrowed the only surviving move to 1 non-counter-four refutation,
    // skip Iterative Deepening (and still allow post-verification if enabled).
    bool skipIterativeDeepening = false;
    if (rootOrder.size() == 1U) {
        const Move m = rootOrder.front();
        const bool ownForbidOverline =
            (sideToMove == renjuChecker_.ruleConfig().forbiddenStone);
        const MoveThreatInfo singleInfo =
            VcfSearcher::analyzeMoveThreats(work, m, sideToMove, ownForbidOverline);
        const bool isCounterFour = (!singleInfo.isImmediateWin && singleInfo.threatCount == 1);
        if (!isCounterFour) {
            skipIterativeDeepening = true;
        }
    }

    // 3. Promote prior-turn TT best move to front of rootOrder if legal and present.
    if (!opponentHadVcf && !opponentHadVct) {
        int dummyScore = 0;
        Move rootTtMove = kInvalidMove;
        (void)tt_.probe(work.hashForSide(sideToMove), 0, -kInfScore, kInfScore, 0, dummyScore,
                        rootTtMove, mainWorker_.ttProbes, mainWorker_.ttHits);
        if (rootTtMove.isValid() && isLegalMove(work, rootTtMove, sideToMove)) {
            auto it = std::find(rootOrder.begin(), rootOrder.end(), rootTtMove);
            if (it != rootOrder.end()) {
                std::rotate(rootOrder.begin(), it, it + 1);
            }
        }
    }

    // 4. Main Iterative Deepening (Lazy SMP when activeThreads_ > 1; single-threaded otherwise).
    if (ctx.rootTrace) ctx.rootTrace->rootOrder = rootOrder;
    Move completedMove = rootOrder.front();
    int completedScore = 0;
    int completedDepth = 0;
    std::vector<Move> completedPv = {completedMove};
    std::vector<ScoredMove> completedTopMoves = {ScoredMove{completedMove, 0}};

    Move prevBestMove = kInvalidMove;
    int prevScore = 0;
    int stableCount = 0;
    std::array<int, kBoardCells> prevRootEstimate{};
    std::array<bool, kBoardCells> hasPrevRootEstimate{};

    // Decision-time defence: zero work unless the pass probe flagged an opponent VCF/VCT. Only
    // proven losses are overruled; an aborted or unaffordable check leaves the move in.
    enum : std::uint8_t { kVerdictUnknown = 0, kVerdictSafe = 1, kVerdictLost = 2 };
    const bool defenseGuard = kEnableDecisionDefense && mainWorker_.enableVcf &&
                              totalVcfBudgetMs > 0 &&
                              (opponentHadVcf || (kDefenseGuardOnVct && opponentHadVct));
    std::array<std::uint8_t, kBoardCells> defenseVerdict{};
    std::uint64_t defenseNodesLeft = capStageNodes(kDefensePoolNodes);
    std::int64_t defensePoolUs = -1;  // Sized from the time left at the first check.
    std::int64_t defenseSpentUs = 0;
    auto microsBetween = [](TimePoint a, TimePoint b) noexcept {
        return std::chrono::duration_cast<std::chrono::microseconds>(b - a).count();
    };
    auto defenseCheck = [&](Move m, TimePoint limit) -> std::uint8_t {
        std::uint8_t& verdict = defenseVerdict[cellIndex(m)];
        if (verdict != kVerdictUnknown) {
            return verdict;
        }
        const TimePoint now = Clock::now();
        TimePoint deadline = limit;
        if (ctx.useTimeLimit) {
            if (defensePoolUs < 0) {
                defensePoolUs = std::clamp<std::int64_t>(
                    microsBetween(now, limit) / kDefensePoolShare, 0,
                    static_cast<std::int64_t>(kDefensePoolCapMs) * 1000);
            }
            // One unresolved check must not drain the pool: later candidates may be lost at once.
            const std::int64_t poolLeftUs = std::max<std::int64_t>(0, defensePoolUs - defenseSpentUs);
            const std::int64_t checkUs =
                std::min(poolLeftUs, std::max<std::int64_t>(defensePoolUs / kDefenseCheckShare, 5000));
            deadline = std::min(limit, now + std::chrono::microseconds(checkUs));
        }
        if (defenseNodesLeft == 0ULL || now >= deadline) {
            return kVerdictUnknown;
        }
        if constexpr (kDefenseCheckVct) {
            buildOppVctHints();
        }
        const OpponentProofResult proof = proveOpponentWinAfterMove(
            work, sideToMove, m, /*checkVcf=*/true, /*checkVct=*/kDefenseCheckVct,
            kDefenseVcfMaxPlies, std::min(defenseNodesLeft, kDefenseVcfMaxNodes), 12,
            kPostVerifyVctDepth, std::min(defenseNodesLeft, kDefenseVctMaxNodes), deadline,
            oppVctHints);
        mainWorker_.nodes += proof.nodes;
        defenseNodesLeft -= std::min(defenseNodesLeft, proof.nodes);
        defenseSpentUs += microsBetween(now, Clock::now());
        verdict = proof.provenLoss ? kVerdictLost : kVerdictSafe;
        return verdict;
    };
    auto settleDefense = [&](TimePoint limit) {
        if (!defenseGuard || completedScore >= kMateThreshold ||
            !isLegalMove(work, completedMove, sideToMove) ||
            defenseCheck(completedMove, limit) != kVerdictLost) {
            return;
        }
        Move replacement = kInvalidMove;
        int tried = 0;
        auto consider = [&](Move m) {
            if (replacement.isValid() || m == completedMove || tried >= kDefenseMaxReplacements ||
                defenseVerdict[cellIndex(m)] == kVerdictLost || !isLegalMove(work, m, sideToMove)) {
                return;
            }
            ++tried;
            if (defenseCheck(m, limit) != kVerdictLost) {
                replacement = m;
            }
        };
        for (const ScoredMove& sm : completedTopMoves) {
            consider(sm.move);
        }
        for (const Move m : rootOrder) {
            consider(m);
        }
        if (!replacement.isValid()) {
            return;
        }
        const std::size_t ci = cellIndex(replacement);
        completedMove = replacement;
        completedPv = {replacement};
        if (hasPrevRootEstimate[ci]) {
            completedScore = prevRootEstimate[ci];
        }
        const auto topIt = std::find_if(completedTopMoves.begin(), completedTopMoves.end(),
                                        [&](const ScoredMove& sm) { return sm.move == replacement; });
        if (topIt != completedTopMoves.end()) {
            std::rotate(completedTopMoves.begin(), topIt, topIt + 1);
        } else {
            completedTopMoves.insert(completedTopMoves.begin(), ScoredMove{replacement, completedScore});
        }
        // Later iterations skip proven losses (a replacement exists, so some move remains).
        std::erase_if(rootOrder, [&](Move m) { return defenseVerdict[cellIndex(m)] == kVerdictLost; });
        const auto rootIt = std::find(rootOrder.begin(), rootOrder.end(), replacement);
        if (rootIt != rootOrder.end()) {
            std::rotate(rootOrder.begin(), rootIt, rootIt + 1);
        }
    };

    if (skipIterativeDeepening) {
        const Move m = completedMove;
        if (work.makeMove(m, sideToMove)) {
            mainWorker_.evaluator->onMakeMove(work, m, sideToMove);
            completedScore = -mainWorker_.evaluator->evaluateCurrent(opp);
            work.unmakeMove();
            mainWorker_.evaluator->onUnmakeMove(work, m, sideToMove);
        }
        completedDepth = 1;
        completedTopMoves = {ScoredMove{m, completedScore}};
    }

    struct SmpBatchGuard {
        VcfSearchStrategy* owner = nullptr;
        bool active = false;
        void finish() noexcept {
            if (active && owner != nullptr) {
                owner->stopAndWaitHelpers();
                active = false;
            }
        }
        ~SmpBatchGuard() { finish(); }
    };

    const bool runParallelId =
        (activeThreads_ > 1 && poolHelperCount_ > 0 && !skipIterativeDeepening &&
         rootOrder.size() > 1U && Clock::now() < idHardDeadline &&
         (mainWorker_.maxNodes == 0ULL || mainWorker_.nodes < mainWorker_.maxNodes));

    SmpBatchGuard smpGuard{this, false};
    if (runParallelId) {
        smpJob_.rootBoard = work;
        smpJob_.sideToMove = sideToMove;
        smpJob_.rootOrder = rootOrder;
        smpJob_.maxDepth = maxDepth_;
        smpJob_.hardDeadline = idHardDeadline;
        smpJob_.maxNodes = mainWorker_.maxNodes;
        smpJob_.enableVcf = mainWorker_.enableVcf;

        stopSearch_.store(false, std::memory_order_relaxed);
        sharedNodes_.store(mainWorker_.nodes, std::memory_order_relaxed);
        mainWorker_.reportedNodes = mainWorker_.nodes;
        startHelperBatch();
        smpGuard.active = true;
    }

    for (int depth = 1; !skipIterativeDeepening && depth <= maxDepth_; ++depth) {
        if (Clock::now() >= idHardDeadline) {
            break;
        }
        if (mainWorker_.maxNodes > 0ULL) {
            const std::uint64_t curNodes =
                runParallelId ? sharedNodes_.load(std::memory_order_relaxed) : mainWorker_.nodes;
            if (curNodes >= mainWorker_.maxNodes) {
                break;
            }
        }

        RootSearchOutcome outcome{};
        const bool useAspiration =
            (depth >= 4 && completedDepth >= 3 && std::abs(completedScore) < kMateThreshold);

        if (!useAspiration) {
            outcome =
                searchRoot(mainWorker_, sideToMove, depth, -kInfScore, kInfScore, rootOrder);
            if (mainWorker_.timeUp) {
                if (outcome.firstMoveCompleted && outcome.bestMove.isValid() &&
                    isLegalMove(work, outcome.bestMove, sideToMove)) {
                    completedMove = outcome.bestMove;
                    completedScore = outcome.bestScore;
                    if (!outcome.pv.empty()) {
                        completedPv = outcome.pv;
                    }
                }
                break;
            }
        } else {
            int delta = 2500;
            int alpha = std::max(-kInfScore, completedScore - delta);
            int beta = std::min(kInfScore, completedScore + delta);
            bool fullWindowUsed = false;
            Move provenFailHighMove = kInvalidMove;
            int provenFailHighScore = -kInfScore;
            std::vector<Move> provenFailHighPv;

            while (true) {
                outcome = searchRoot(mainWorker_, sideToMove, depth, alpha, beta, rootOrder);
                if (mainWorker_.timeUp) {
                    if (fullWindowUsed && outcome.firstMoveCompleted &&
                        outcome.bestMove.isValid() &&
                        isLegalMove(work, outcome.bestMove, sideToMove)) {
                        completedMove = outcome.bestMove;
                        completedScore = outcome.bestScore;
                        if (!outcome.pv.empty()) {
                            completedPv = outcome.pv;
                        }
                    } else if (provenFailHighMove.isValid() &&
                               isLegalMove(work, provenFailHighMove, sideToMove)) {
                        completedMove = provenFailHighMove;
                        completedScore = provenFailHighScore;
                        if (!provenFailHighPv.empty()) {
                            completedPv = provenFailHighPv;
                        }
                    }
                    break;
                }

                if (outcome.bestScore >= beta && outcome.bestMove.isValid() &&
                    isLegalMove(work, outcome.bestMove, sideToMove)) {
                    provenFailHighMove = outcome.bestMove;
                    provenFailHighScore = outcome.bestScore;
                    provenFailHighPv = outcome.pv;
                    const auto fhIt =
                        std::find(rootOrder.begin(), rootOrder.end(), provenFailHighMove);
                    if (fhIt != rootOrder.end()) {
                        std::rotate(rootOrder.begin(), fhIt, fhIt + 1);
                    }
                }

                if (outcome.bestScore <= alpha && alpha > -kInfScore) {
                    if (outcome.bestScore <= -kMateThreshold) {
                        alpha = -kInfScore;
                    } else {
                        delta *= 4;
                        if (delta >= 50000) {
                            alpha = -kInfScore;
                            beta = kInfScore;
                            fullWindowUsed = true;
                        } else {
                            alpha = std::max(-kInfScore, completedScore - delta);
                        }
                    }
                } else if (outcome.bestScore >= beta && beta < kInfScore) {
                    if (outcome.bestScore >= kMateThreshold) {
                        beta = kInfScore;
                    } else {
                        delta *= 4;
                        if (delta >= 50000) {
                            alpha = -kInfScore;
                            beta = kInfScore;
                            fullWindowUsed = true;
                        } else {
                            beta = std::min(kInfScore, completedScore + delta);
                        }
                    }
                } else {
                    break;
                }
            }

            if (mainWorker_.timeUp) {
                break;
            }
        }

        if (outcome.bestMove.isValid() && isLegalMove(work, outcome.bestMove, sideToMove)) {
            completedMove = outcome.bestMove;
            completedScore = outcome.bestScore;
            completedDepth = depth;
            if (!outcome.pv.empty()) {
                completedPv = outcome.pv;
            }
            if (!outcome.scoredMoves.empty()) {
                std::vector<ScoredMove> sorted;
                std::vector<ScoredMove> exactSorted;
                sorted.reserve(outcome.scoredMoves.size());
                for (std::size_t si = 0; si < outcome.scoredMoves.size(); ++si) {
                    ScoredMove sm = outcome.scoredMoves[si];
                    const bool isExact =
                        (si < outcome.scoredExact.size()) && (outcome.scoredExact[si] != 0U);
                    const std::size_t ci = cellIndex(sm.move);
                    if (isExact || sm.move == completedMove) {
                        prevRootEstimate[ci] = sm.score;
                        hasPrevRootEstimate[ci] = true;
                        exactSorted.push_back(sm);
                    } else if (hasPrevRootEstimate[ci]) {
                        sm.score = std::min(sm.score, prevRootEstimate[ci]);
                        prevRootEstimate[ci] = sm.score;
                    } else {
                        prevRootEstimate[ci] = sm.score;
                        hasPrevRootEstimate[ci] = true;
                    }
                    sorted.push_back(sm);
                }
                std::stable_sort(sorted.begin(), sorted.end(),
                                 [](const ScoredMove& a, const ScoredMove& b) {
                                     return a.score > b.score;
                                 });
                std::stable_sort(exactSorted.begin(), exactSorted.end(),
                                 [](const ScoredMove& a, const ScoredMove& b) {
                                     return a.score > b.score;
                                 });
                const std::size_t desiredTop =
                    (ctx.rootTemp > 0.0 && ctx.rootTopK > 5)
                        ? static_cast<std::size_t>(ctx.rootTopK)
                        : 5U;
                const std::size_t topN = std::min<std::size_t>(sorted.size(), desiredTop);
                completedTopMoves.assign(sorted.begin(),
                                         sorted.begin() + static_cast<std::ptrdiff_t>(topN));

                std::vector<Move> nextOrder;
                nextOrder.reserve(rootOrder.size());
                nextOrder.push_back(completedMove);
                for (const ScoredMove& sm : exactSorted) {
                    if (sm.move != completedMove) {
                        nextOrder.push_back(sm.move);
                    }
                }
                for (const Move m : rootOrder) {
                    if (std::find(nextOrder.begin(), nextOrder.end(), m) == nextOrder.end()) {
                        nextOrder.push_back(m);
                    }
                }
                rootOrder = std::move(nextOrder);
            }
        }

        if (depth >= kDefenseMinDepth) {
            settleDefense(idHardDeadline);
        }

        if (completedScore >= kMateThreshold ||
            (completedScore <= -kMateThreshold && depth >= 4)) {
            break;
        }

        const int secondBestScore = (completedTopMoves.size() >= 2U)
                                        ? completedTopMoves[1].score
                                        : (completedScore - 1000);

        if (mainWorker_.maxNodes == 0ULL) {
            if constexpr (kEnableDynamicTime) {
                if (timeManager_.shouldStopAfterDepth(completedDepth, completedMove, prevBestMove,
                                                      completedScore, prevScore, secondBestScore,
                                                      stableCount) ||
                    Clock::now() >= idHardDeadline) {
                    break;
                }
            } else {
                const TimePoint now = Clock::now();
                if (now >= softDeadline || now >= idHardDeadline) {
                    break;
                }
            }
        } else {
            const std::uint64_t curNodes =
                runParallelId ? sharedNodes_.load(std::memory_order_relaxed) : mainWorker_.nodes;
            if (Clock::now() >= idHardDeadline || curNodes >= mainWorker_.maxNodes) {
                break;
            }
        }

        prevBestMove = completedMove;
        prevScore = completedScore;
    }

    // Stop and join helper threads immediately once main iterative deepening finishes.
    if (runParallelId) {
        smpGuard.finish();

        // Aggregate per-thread node counts and lock-free TT probe/hit statistics.
        std::uint64_t totalNodes = mainWorker_.nodes;
        std::uint64_t totalProbes = mainWorker_.ttProbes;
        std::uint64_t totalHits = mainWorker_.ttHits;
        for (const auto& hw : helperWorkers_) {
            totalNodes += hw->nodes;
            totalProbes += hw->ttProbes;
            totalHits += hw->ttHits;
        }
        mainWorker_.nodes = totalNodes;
        tt_.addStats(totalProbes, totalHits);
        mainWorker_.ttProbes = 0ULL;
        mainWorker_.ttHits = 0ULL;

        // Populate main worker's completed result for standard depth/score thread voting.
        mainWorker_.bestMove = completedMove;
        mainWorker_.bestScore = completedScore;
        mainWorker_.completedDepth = completedDepth;
        mainWorker_.bestPv = completedPv;
        mainWorker_.topMoves = completedTopMoves;
        mainWorker_.hasResult =
            (completedDepth > 0 && completedMove.isValid() && isLegalMove(work, completedMove, sideToMove));

        std::vector<const SearchWorker*> validWorkers;
        validWorkers.reserve(1U + helperWorkers_.size());
        if (mainWorker_.hasResult) {
            validWorkers.push_back(&mainWorker_);
        }
        for (const auto& hw : helperWorkers_) {
            if (hw->hasResult && hw->completedDepth > 0 && hw->bestMove.isValid() &&
                isLegalMove(work, hw->bestMove, sideToMove)) {
                validWorkers.push_back(hw.get());
            }
        }

        if (validWorkers.size() >= 2U) {
            const SearchWorker* bestWorker = validWorkers.front();

            // 1) If any worker proved a winning mate, choose the shortest mate (highest score).
            const SearchWorker* bestWinWorker = nullptr;
            for (const SearchWorker* w : validWorkers) {
                if (w->bestScore >= kMateThreshold) {
                    if (bestWinWorker == nullptr || w->bestScore > bestWinWorker->bestScore ||
                        (w->bestScore == bestWinWorker->bestScore &&
                         w->completedDepth > bestWinWorker->completedDepth)) {
                        bestWinWorker = w;
                    }
                }
            }

            if (bestWinWorker != nullptr) {
                bestWorker = bestWinWorker;
            } else {
                // 2) Check if all valid workers see a forced loss -> pick longest resistance.
                bool allLosing = true;
                for (const SearchWorker* w : validWorkers) {
                    if (w->bestScore > -kMateThreshold) {
                        allLosing = false;
                        break;
                    }
                }

                if (allLosing) {
                    for (const SearchWorker* w : validWorkers) {
                        if (w->bestScore > bestWorker->bestScore ||
                            (w->bestScore == bestWorker->bestScore &&
                             w->completedDepth > bestWorker->completedDepth)) {
                            bestWorker = w;
                        }
                    }
                } else {
                    // 3) Standard Stockfish-style depth + score voting.
                    int maxCompletedDepth = 0;
                    for (const SearchWorker* w : validWorkers) {
                        maxCompletedDepth = std::max(maxCompletedDepth, w->completedDepth);
                    }

                    std::vector<const SearchWorker*> voters;
                    voters.reserve(validWorkers.size());
                    for (const SearchWorker* w : validWorkers) {
                        // Exclude threads lagging 2+ plies behind the deepest completed search
                        // (always keep main thread if within 1 ply).
                        if (w->completedDepth + 1 >= maxCompletedDepth) {
                            voters.push_back(w);
                        }
                    }
                    if (voters.empty()) {
                        voters = validWorkers;
                    }

                    int minScore = 50000;
                    for (const SearchWorker* w : voters) {
                        const int sNorm = std::clamp(w->bestScore, -50000, 50000);
                        minScore = std::min(minScore, sNorm);
                    }

                    std::array<std::int64_t, kBoardCells> moveVotes{};
                    std::array<const SearchWorker*, kBoardCells> bestForMove{};
                    for (const SearchWorker* w : voters) {
                        const std::size_t ci = cellIndex(w->bestMove);
                        const int sNorm = std::clamp(w->bestScore, -50000, 50000);
                        const std::int64_t weight =
                            (static_cast<std::int64_t>(sNorm - minScore) / 100 + 14) *
                            static_cast<std::int64_t>(w->completedDepth);
                        moveVotes[ci] += weight;

                        const SearchWorker* cur = bestForMove[ci];
                        if (cur == nullptr || w->completedDepth > cur->completedDepth ||
                            (w->completedDepth == cur->completedDepth &&
                             ((w->threadId == 0 && cur->threadId != 0) ||
                              (cur->threadId != 0 && w->bestScore > cur->bestScore)))) {
                            bestForMove[ci] = w;
                        }
                    }

                    // Default to main thread's representative if main is in voters, else first voter.
                    const SearchWorker* seed = voters.front();
                    bestWorker = bestForMove[cellIndex(seed->bestMove)];
                    std::int64_t bestVote = moveVotes[cellIndex(seed->bestMove)];

                    for (const SearchWorker* w : voters) {
                        const std::size_t ci = cellIndex(w->bestMove);
                        const SearchWorker* rep = bestForMove[ci];
                        if (rep == nullptr || rep == bestWorker) {
                            continue;
                        }
                        if (moveVotes[ci] > bestVote) {
                            if (rep->bestScore <= -kMateThreshold &&
                                bestWorker->bestScore > -kMateThreshold &&
                                rep->completedDepth <= bestWorker->completedDepth) {
                                continue;
                            }
                            bestVote = moveVotes[ci];
                            bestWorker = rep;
                        }
                    }
                }
            }

            if (bestWorker != nullptr && bestWorker != &mainWorker_) {
                completedMove = bestWorker->bestMove;
                completedScore = bestWorker->bestScore;
                completedDepth = bestWorker->completedDepth;
                if (!bestWorker->bestPv.empty()) {
                    completedPv = bestWorker->bestPv;
                } else {
                    completedPv = {completedMove};
                }
                if (!bestWorker->topMoves.empty()) {
                    completedTopMoves = bestWorker->topMoves;
                    for (const ScoredMove& sm : completedTopMoves) {
                        if (sm.move.isValid()) {
                            prevRootEstimate[cellIndex(sm.move)] = sm.score;
                            hasPrevRootEstimate[cellIndex(sm.move)] = true;
                        }
                    }
                }
            }
        } else if (validWorkers.size() == 1U && validWorkers.front() != &mainWorker_) {
            const SearchWorker* hw = validWorkers.front();
            completedMove = hw->bestMove;
            completedScore = hw->bestScore;
            completedDepth = hw->completedDepth;
            completedPv = hw->bestPv.empty() ? std::vector<Move>{completedMove} : hw->bestPv;
            if (!hw->topMoves.empty()) {
                completedTopMoves = hw->topMoves;
            }
        }
    } else {
        tt_.addStats(mainWorker_.ttProbes, mainWorker_.ttHits);
        mainWorker_.ttProbes = 0ULL;
        mainWorker_.ttHits = 0ULL;
    }

    // Restore turn hard deadline before post-verification.
    mainWorker_.hardDeadline = turnHardDeadline;

    if (!isLegalMove(work, completedMove, sideToMove)) {
        completedMove = candidates.front();
    }

    // Settle the final move too: partial iterations and the helper vote can change it after the
    // last in-search check. Whatever the pool has left is all it may use.
    if (defenseGuard) {
        const TimePoint finalLimit = turnHardDeadline - std::chrono::milliseconds(kHardSafetyGuardMs);
        settleDefense(finalLimit);
    }

    // 5. Final-Move Post-Verification (reserved budget <= postVerifyDeadline).
    if constexpr (kEnablePostVerification) {
        if (mainWorker_.enableVcf && isLegalMove(work, completedMove, sideToMove) &&
            (!ctx.useTimeLimit || computeRemainingMs(postVerifyDeadline) > 2)) {
            const TimePoint pvEnd =
                stageDeadline(postVerifyDeadline, Clock::now(), kPostVerifyBudgetCapMs);

            std::vector<Move> verifyOrder;
            verifyOrder.reserve(rootOrder.size() + completedTopMoves.size() + 4U);
            auto pushUniqueLegal = [&](Move m) {
                if (isLegalMove(work, m, sideToMove) &&
                    std::find(verifyOrder.begin(), verifyOrder.end(), m) == verifyOrder.end()) {
                    verifyOrder.push_back(m);
                }
            };
            pushUniqueLegal(completedMove);
            for (const ScoredMove& sm : completedTopMoves) {
                if (!rootProvenLoss[cellIndex(sm.move)].proven) {
                    pushUniqueLegal(sm.move);
                }
            }
            for (const Move m : rootOrder) {
                if (!rootProvenLoss[cellIndex(m)].proven) {
                    pushUniqueLegal(m);
                }
            }
            if (verifyOrder.size() <= 1U) {
                for (const Move m : rootOrder) {
                    pushUniqueLegal(m);
                }
            }

            buildOppVctHints();

            std::array<bool, kBoardCells> pvTested{};
            Move bestResistanceMove = kInvalidMove;
            int bestResistancePlies = -1;
            std::uint64_t bestResistanceNodes = 0ULL;

            auto recordResistance = [&](Move m, int plies, std::uint64_t proofNodes) noexcept {
                if (!bestResistanceMove.isValid() || plies > bestResistancePlies ||
                    (plies == bestResistancePlies && proofNodes > bestResistanceNodes)) {
                    bestResistanceMove = m;
                    bestResistancePlies = plies;
                    bestResistanceNodes = proofNodes;
                }
            };

            for (const Move m : candidates) {
                const ProofLossInfo& info = rootProvenLoss[cellIndex(m)];
                if (info.proven && isLegalMove(work, m, sideToMove)) {
                    recordResistance(m, info.proofPlies, info.nodes);
                }
            }

            auto promoteSelectedMove = [&](Move chosen) {
                if (chosen == completedMove) {
                    return;
                }
                completedMove = chosen;
                completedPv = {chosen};
                const std::size_t chosenIdx = cellIndex(chosen);
                if (hasPrevRootEstimate[chosenIdx]) {
                    completedScore = prevRootEstimate[chosenIdx];
                }
                auto topIt = std::find_if(completedTopMoves.begin(), completedTopMoves.end(),
                                          [&](const ScoredMove& sm) { return sm.move == chosen; });
                if (topIt != completedTopMoves.end()) {
                    std::rotate(completedTopMoves.begin(), topIt, topIt + 1);
                } else {
                    completedTopMoves.insert(completedTopMoves.begin(),
                                             ScoredMove{chosen, completedScore});
                    if (completedTopMoves.size() > 5U) {
                        completedTopMoves.resize(5U);
                    }
                }
            };

            bool accepted = false;
            int checked = 0;
            for (std::size_t idx = 0;
                 idx < verifyOrder.size() && checked < kPostVerifyMaxCandidates; ++idx) {
                const Move cand = verifyOrder[idx];
                const std::size_t ci = cellIndex(cand);
                if (pvTested[ci] || !isLegalMove(work, cand, sideToMove)) {
                    continue;
                }
                pvTested[ci] = true;

                if (rootProvenLoss[ci].proven) {
                    recordResistance(cand, rootProvenLoss[ci].proofPlies, rootProvenLoss[ci].nodes);
                    continue;
                }

                TimePoint candDeadline = pvEnd;
                if (ctx.useTimeLimit) {
                    const int remMs = computeRemainingMs(pvEnd);
                    if (remMs <= 2) {
                        if (checked > 0) {
                            promoteSelectedMove(cand);
                            accepted = true;
                        }
                        break;
                    }
                    int perMoveMs = 0;
                    if (checked == 0) {
                        perMoveMs = std::min(remMs, kPostVerifyFirstMoveMs);
                    } else {
                        const int slots = std::max(1, kPostVerifyMaxCandidates - checked);
                        const int fairShare = std::clamp(remMs / slots, 35, kPostVerifyNextMoveMs);
                        perMoveMs = std::min(remMs, fairShare);
                    }
                    candDeadline = stageDeadline(pvEnd, Clock::now(), perMoveMs);
                }
                const OpponentProofResult proof = proveOpponentWinAfterMove(
                    work, sideToMove, cand, /*checkVcf=*/true, /*checkVct=*/true, 20,
                    capStageNodes(kPostVerifyVcfMaxNodes), 12, kPostVerifyVctDepth,
                    capStageNodes(kPostVerifyVctMaxNodes), candDeadline, oppVctHints);
                mainWorker_.nodes += proof.nodes;
                ++checked;

                if (!proof.provenLoss) {
                    promoteSelectedMove(cand);
                    accepted = true;
                    break;
                }

                rootProvenLoss[ci] = ProofLossInfo{true, proof.proofPlies, proof.nodes};
                recordResistance(cand, proof.proofPlies, proof.nodes);

                for (auto it = proof.oppPv.rbegin(); it != proof.oppPv.rend(); ++it) {
                    const Move pm = *it;
                    const auto existing = std::find(oppVctHints.begin(), oppVctHints.end(), pm);
                    if (existing != oppVctHints.end()) {
                        std::rotate(oppVctHints.begin(), existing, existing + 1);
                    } else {
                        oppVctHints.insert(oppVctHints.begin(), pm);
                    }
                }
                const std::size_t insertBase = std::min(idx + 2U, verifyOrder.size());
                std::size_t inserted = 0;
                for (std::size_t pi = 0; pi < proof.oppPv.size() && pi < 3U; ++pi) {
                    const Move dm = proof.oppPv[pi];
                    if (!isLegalMove(work, dm, sideToMove)) {
                        continue;
                    }
                    const std::size_t dci = cellIndex(dm);
                    if (pvTested[dci] || rootProvenLoss[dci].proven) {
                        continue;
                    }
                    const auto existing = std::find(verifyOrder.begin(), verifyOrder.end(), dm);
                    if (existing == verifyOrder.end()) {
                        verifyOrder.insert(
                            verifyOrder.begin() +
                                static_cast<std::ptrdiff_t>(insertBase + inserted),
                            dm);
                        ++inserted;
                    } else if (static_cast<std::size_t>(existing - verifyOrder.begin()) >
                               insertBase + inserted) {
                        verifyOrder.erase(existing);
                        verifyOrder.insert(
                            verifyOrder.begin() +
                                static_cast<std::ptrdiff_t>(insertBase + inserted),
                            dm);
                        ++inserted;
                    }
                }
            }

            if (!accepted && bestResistanceMove.isValid() &&
                isLegalMove(work, bestResistanceMove, sideToMove)) {
                promoteSelectedMove(bestResistanceMove);
            }
        }
    }

    // 6. Optional root softmax sampling for continuous strength < 100.
    // Bypassed completely when rootTemp <= 0.0 (strength == 100) or on immediate 5-in-a-row.
    if (ctx.rootTemp > 0.0 && ctx.rootTopK > 1 &&
        !winChecker_.wouldWin(work, completedMove, sideToMove)) {
        const std::size_t maxPool = static_cast<std::size_t>(ctx.rootTopK);
        std::vector<ScoredMove> samplePool;
        samplePool.reserve(maxPool);

        auto tryPush = [&](Move m, int score) {
            if (samplePool.size() >= maxPool || !isLegalMove(work, m, sideToMove)) {
                return;
            }
            for (const ScoredMove& existing : samplePool) {
                if (existing.move == m) {
                    return;
                }
            }
            samplePool.push_back(ScoredMove{m, score});
        };

        tryPush(completedMove, completedScore);
        for (const ScoredMove& sm : completedTopMoves) {
            tryPush(sm.move, sm.score);
        }
        if (samplePool.size() < maxPool) {
            for (const Move m : rootOrder) {
                if (samplePool.size() >= maxPool) {
                    break;
                }
                if (!isLegalMove(work, m, sideToMove)) {
                    continue;
                }
                bool seen = false;
                for (const ScoredMove& existing : samplePool) {
                    if (existing.move == m) {
                        seen = true;
                        break;
                    }
                }
                if (seen) {
                    continue;
                }
                int estScore = 0;
                const std::size_t ci = cellIndex(m);
                if (hasPrevRootEstimate[ci]) {
                    estScore = prevRootEstimate[ci];
                } else if (work.makeMove(m, sideToMove)) {
                    mainWorker_.evaluator->onMakeMove(work, m, sideToMove);
                    estScore = -mainWorker_.evaluator->evaluateCurrent(opp);
                    work.unmakeMove();
                    mainWorker_.evaluator->onUnmakeMove(work, m, sideToMove);
                }
                samplePool.push_back(ScoredMove{m, estScore});
            }
        }

        if (samplePool.size() >= 2U) {
            std::uint64_t rngState =
                makeTurnRngState(ctx.seed, work.hashForSide(sideToMove), ctx.turnNumber);
            const std::size_t picked = sampleSoftmaxIndex(samplePool, ctx.rootTemp, rngState);
            if (picked != 0U) {
                completedMove = samplePool[picked].move;
                completedScore = samplePool[picked].score;
                completedPv = {completedMove};
            }
        }
    }

    if (ctx.rootTrace) ctx.rootTrace->completedDepth = completedDepth;
    result.move = completedMove;
    result.stats.depth = std::max(completedDepth, 1);
    result.stats.nodes = std::max<std::uint64_t>(mainWorker_.nodes, 1ULL);
    result.stats.score = completedScore;
    result.stats.pv = completedPv;
    result.stats.topMoves = completedTopMoves;
    result.stats.ttHitRate = tt_.hitRate();
    result.stats.timeMs = computeElapsedMs(startPoint);
    result.stats.nps = computeSafeNps(result.stats.nodes, result.stats.timeMs);

    return result;
}

}  // namespace omok
