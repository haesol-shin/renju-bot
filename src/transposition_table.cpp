#include "omok/transposition_table.hpp"

#include <algorithm>
#include <cstdint>

namespace omok {

namespace {

std::size_t computePowerOfTwoBuckets(std::size_t sizeMb) noexcept {
    constexpr std::size_t kMinBuckets = 256U;
    const std::size_t clampedMb = (sizeMb == 0U) ? 1U : sizeMb;
    const std::size_t targetBytes = clampedMb * 1024U * 1024U;
    const std::size_t maxBuckets = targetBytes / sizeof(TTBucket);

    std::size_t buckets = kMinBuckets;
    while ((buckets << 1U) <= maxBuckets && (buckets << 1U) > buckets) {
        buckets <<= 1U;
    }
    return buckets;
}

}  // namespace

TranspositionTable::TranspositionTable(std::size_t sizeMb) {
    const std::size_t count = computePowerOfTwoBuckets(sizeMb);
    table_.resize(count);
    mask_ = count - 1U;

    // Pre-touch every bucket once at construction to eliminate Windows lazy page-fault spikes.
    for (std::size_t i = 0; i < count; ++i) {
        table_[i] = TTBucket{};
    }
}

void TranspositionTable::newGeneration() noexcept {
    generation_ = static_cast<std::uint8_t>((generation_ + 1U) & 0x3FU);
}

void TranspositionTable::clear() noexcept {
    std::fill(table_.begin(), table_.end(), TTBucket{});
    generation_ = 0;
    resetStats();
}

void TranspositionTable::resetStats() noexcept {
    probes_ = 0;
    hits_ = 0;
}

std::uint16_t TranspositionTable::packMove(Move m) noexcept {
    if (!m.isValid()) {
        return kNoMove;
    }
    return static_cast<std::uint16_t>((m.r << 4) | m.c);
}

Move TranspositionTable::unpackMove(std::uint16_t packed) noexcept {
    if (packed == kNoMove) {
        return kInvalidMove;
    }
    const int r = static_cast<int>(packed >> 4U);
    const int c = static_cast<int>(packed & 0x0FU);
    if (r >= kBoardSize || c >= kBoardSize) {
        return kInvalidMove;
    }
    return Move{r, c};
}

int TranspositionTable::scoreToTT(int score, int ply) noexcept {
    if (score >= kMateThreshold) {
        return score + ply;
    }
    if (score <= -kMateThreshold) {
        return score - ply;
    }
    return score;
}

int TranspositionTable::scoreFromTT(int score, int ply) noexcept {
    if (score >= kMateThreshold) {
        return score - ply;
    }
    if (score <= -kMateThreshold) {
        return score + ply;
    }
    return score;
}

bool TranspositionTable::probe(std::uint64_t key, int depth, int alpha, int beta, int ply,
                               int& outScore, Move& outBestMove) noexcept {
    ++probes_;
    outBestMove = kInvalidMove;

    const TTBucket& bucket = table_[static_cast<std::size_t>(key) & mask_];
    for (const TTEntry& entry : bucket.entries) {
        const TTBound bound = entry.bound();
        if (bound == TTBound::None || entry.key != key) {
            continue;
        }

        ++hits_;
        outBestMove = unpackMove(entry.bestMove);

        if (static_cast<int>(entry.depth) < depth) {
            return false;
        }

        const int ttScore = scoreFromTT(static_cast<int>(entry.score), ply);
        if (bound == TTBound::Exact) {
            outScore = ttScore;
            return true;
        }
        if (bound == TTBound::Lower && ttScore >= beta) {
            outScore = ttScore;
            return true;
        }
        if (bound == TTBound::Upper && ttScore <= alpha) {
            outScore = ttScore;
            return true;
        }
        return false;
    }
    return false;
}

void TranspositionTable::store(std::uint64_t key, int score, int depth, TTBound bound,
                               Move bestMove, int ply) noexcept {
    TTBucket& bucket = table_[static_cast<std::size_t>(key) & mask_];
    const std::uint8_t clampedDepth =
        static_cast<std::uint8_t>(std::clamp(depth, 0, 255));
    const std::uint16_t packedMove = packMove(bestMove);

    int emptyIdx = -1;
    int victimIdx = 0;
    int lowestPriority = 1000000;

    for (int i = 0; i < 4; ++i) {
        TTEntry& entry = bucket.entries[static_cast<std::size_t>(i)];
        const TTBound existingBound = entry.bound();
        if (existingBound == TTBound::None) {
            if (emptyIdx < 0) {
                emptyIdx = i;
            }
            continue;
        }

        if (entry.key == key) {
            const bool shouldReplace =
                (clampedDepth >= entry.depth) || (bound == TTBound::Exact) ||
                (entry.generation() != generation_);
            if (!shouldReplace) {
                if (entry.bestMove == kNoMove && packedMove != kNoMove) {
                    entry.bestMove = packedMove;
                }
                return;
            }

            // Preserve previous best move on same key if the new store has no best move (e.g., fail-low).
            const std::uint16_t finalMove =
                (packedMove != kNoMove) ? packedMove : entry.bestMove;
            entry.key = key;
            entry.score = static_cast<std::int32_t>(scoreToTT(score, ply));
            entry.bestMove = finalMove;
            entry.depth = clampedDepth;
            entry.boundAndGen = TTEntry::packBoundAndGen(bound, generation_);
            return;
        }

        const int priority = (entry.generation() == generation_)
                                 ? static_cast<int>(entry.depth)
                                 : (static_cast<int>(entry.depth) - 64);
        if (priority < lowestPriority) {
            lowestPriority = priority;
            victimIdx = i;
        }
    }

    const int targetIdx = (emptyIdx >= 0) ? emptyIdx : victimIdx;
    TTEntry& target = bucket.entries[static_cast<std::size_t>(targetIdx)];
    target.key = key;
    target.score = static_cast<std::int32_t>(scoreToTT(score, ply));
    target.bestMove = packedMove;
    target.depth = clampedDepth;
    target.boundAndGen = TTEntry::packBoundAndGen(bound, generation_);
}

double TranspositionTable::hitRate() const noexcept {
    if (probes_ == 0ULL) {
        return 0.0;
    }
    return static_cast<double>(hits_) / static_cast<double>(probes_);
}

}  // namespace omok
