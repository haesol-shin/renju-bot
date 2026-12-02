#include "omok/transposition_table.hpp"

#include <algorithm>
#include <atomic>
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
    table_ = std::make_unique<TTBucket[]>(count);
    bucketCount_ = count;
    mask_ = count - 1U;

    // Pre-touch every bucket once at construction to eliminate Windows lazy page-fault spikes.
    for (std::size_t i = 0; i < count; ++i) {
        for (TTEntry& entry : table_[i].entries) {
            entry.keyXorData.store(0ULL, std::memory_order_relaxed);
            entry.data.store(0ULL, std::memory_order_relaxed);
        }
    }
}

void TranspositionTable::newGeneration() noexcept {
    const std::uint8_t cur = generation_.load(std::memory_order_relaxed);
    generation_.store(static_cast<std::uint8_t>((cur + 1U) & 0x3FU), std::memory_order_relaxed);
}

void TranspositionTable::clear() noexcept {
    for (std::size_t i = 0; i < bucketCount_; ++i) {
        for (TTEntry& entry : table_[i].entries) {
            entry.keyXorData.store(0ULL, std::memory_order_relaxed);
            entry.data.store(0ULL, std::memory_order_relaxed);
        }
    }
    generation_.store(0U, std::memory_order_relaxed);
    resetStats();
}

void TranspositionTable::resetStats() noexcept {
    probes_.store(0ULL, std::memory_order_relaxed);
    hits_.store(0ULL, std::memory_order_relaxed);
}

void TranspositionTable::addStats(std::uint64_t probes, std::uint64_t hits) noexcept {
    if (probes > 0ULL) {
        probes_.fetch_add(probes, std::memory_order_relaxed);
    }
    if (hits > 0ULL) {
        hits_.fetch_add(hits, std::memory_order_relaxed);
    }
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
                               int& outScore, Move& outBestMove, std::uint64_t& localProbes,
                               std::uint64_t& localHits) const noexcept {
    ++localProbes;
    outBestMove = kInvalidMove;

    const TTBucket& bucket = table_[static_cast<std::size_t>(key) & mask_];
    for (const TTEntry& entry : bucket.entries) {
        const std::uint64_t rawData = entry.data.load(std::memory_order_relaxed);
        const TTBound bound = TTEntry::unpackBound(rawData);
        if (bound == TTBound::None) {
            continue;
        }
        const std::uint64_t rawKeyXor = entry.keyXorData.load(std::memory_order_relaxed);
        if ((rawKeyXor ^ rawData) != key) {
            continue;
        }

        ++localHits;
        outBestMove = unpackMove(TTEntry::unpackBestMove(rawData));

        if (static_cast<int>(TTEntry::unpackDepth(rawData)) < depth) {
            return false;
        }

        const int ttScore = scoreFromTT(static_cast<int>(TTEntry::unpackScore(rawData)), ply);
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

bool TranspositionTable::probe(std::uint64_t key, int depth, int alpha, int beta, int ply,
                               int& outScore, Move& outBestMove) noexcept {
    std::uint64_t localProbes = 0ULL;
    std::uint64_t localHits = 0ULL;
    const bool cutoff =
        probe(key, depth, alpha, beta, ply, outScore, outBestMove, localProbes, localHits);
    addStats(localProbes, localHits);
    return cutoff;
}

void TranspositionTable::store(std::uint64_t key, int score, int depth, TTBound bound,
                               Move bestMove, int ply) noexcept {
    TTBucket& bucket = table_[static_cast<std::size_t>(key) & mask_];
    const std::uint8_t clampedDepth = static_cast<std::uint8_t>(std::clamp(depth, 0, 255));
    const std::uint16_t packedMove = packMove(bestMove);
    const std::uint8_t gen = generation_.load(std::memory_order_relaxed);
    const std::int32_t ttScore = static_cast<std::int32_t>(scoreToTT(score, ply));

    int emptyIdx = -1;
    int victimIdx = 0;
    int lowestPriority = 1000000;

    for (int i = 0; i < 4; ++i) {
        TTEntry& entry = bucket.entries[static_cast<std::size_t>(i)];
        const std::uint64_t rawData = entry.data.load(std::memory_order_relaxed);
        const TTBound existingBound = TTEntry::unpackBound(rawData);
        if (existingBound == TTBound::None) {
            if (emptyIdx < 0) {
                emptyIdx = i;
            }
            continue;
        }

        const std::uint64_t rawKeyXor = entry.keyXorData.load(std::memory_order_relaxed);
        const std::uint64_t existingKey = rawKeyXor ^ rawData;
        const std::uint8_t existingDepth = TTEntry::unpackDepth(rawData);
        const std::uint8_t existingGen = TTEntry::unpackGeneration(rawData);

        if (existingKey == key) {
            const std::uint16_t existingMove = TTEntry::unpackBestMove(rawData);
            const bool shouldReplace = (clampedDepth >= existingDepth) ||
                                       (bound == TTBound::Exact) || (existingGen != gen);
            if (!shouldReplace) {
                if (existingMove == kNoMove && packedMove != kNoMove) {
                    const std::uint64_t patchedData = TTEntry::packData(
                        TTEntry::unpackScore(rawData), packedMove, existingDepth,
                        TTEntry::packBoundAndGen(existingBound, existingGen));
                    entry.data.store(patchedData, std::memory_order_relaxed);
                    entry.keyXorData.store(key ^ patchedData, std::memory_order_relaxed);
                }
                return;
            }

            // Preserve previous best move on same key if the new store has no best move (e.g., fail-low).
            const std::uint16_t finalMove = (packedMove != kNoMove) ? packedMove : existingMove;
            const std::uint64_t newData = TTEntry::packData(
                ttScore, finalMove, clampedDepth, TTEntry::packBoundAndGen(bound, gen));
            entry.data.store(newData, std::memory_order_relaxed);
            entry.keyXorData.store(key ^ newData, std::memory_order_relaxed);
            return;
        }

        const int priority = (existingGen == gen) ? static_cast<int>(existingDepth)
                                                  : (static_cast<int>(existingDepth) - 64);
        if (priority < lowestPriority) {
            lowestPriority = priority;
            victimIdx = i;
        }
    }

    const int targetIdx = (emptyIdx >= 0) ? emptyIdx : victimIdx;
    TTEntry& target = bucket.entries[static_cast<std::size_t>(targetIdx)];
    const std::uint64_t newData =
        TTEntry::packData(ttScore, packedMove, clampedDepth, TTEntry::packBoundAndGen(bound, gen));
    target.data.store(newData, std::memory_order_relaxed);
    target.keyXorData.store(key ^ newData, std::memory_order_relaxed);
}

double TranspositionTable::hitRate() const noexcept {
    const std::uint64_t p = probes_.load(std::memory_order_relaxed);
    if (p == 0ULL) {
        return 0.0;
    }
    const std::uint64_t h = hits_.load(std::memory_order_relaxed);
    return static_cast<double>(h) / static_cast<double>(p);
}

}  // namespace omok
