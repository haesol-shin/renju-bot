#include "omok/transposition_table.hpp"

#include <algorithm>
#include <cstdint>

namespace omok {

namespace {

std::size_t computePowerOfTwoEntries(std::size_t sizeMb) noexcept {
    constexpr std::size_t kMinEntries = 1024U;
    const std::size_t clampedMb = (sizeMb == 0U) ? 1U : sizeMb;
    const std::size_t targetBytes = clampedMb * 1024U * 1024U;
    const std::size_t maxEntries = targetBytes / sizeof(TTEntry);

    std::size_t entries = kMinEntries;
    while ((entries << 1U) <= maxEntries && (entries << 1U) > entries) {
        entries <<= 1U;
    }
    return entries;
}

}  // namespace

TranspositionTable::TranspositionTable(std::size_t sizeMb) {
    const std::size_t count = computePowerOfTwoEntries(sizeMb);
    table_.resize(count);
    mask_ = count - 1U;

    // Pre-touch every entry once at construction to eliminate Windows lazy page-fault spikes.
    for (std::size_t i = 0; i < count; ++i) {
        table_[i] = TTEntry{};
    }
}

void TranspositionTable::newGeneration() noexcept {
    generation_ = static_cast<std::uint8_t>((generation_ + 1U) & 0x3FU);
}

void TranspositionTable::clear() noexcept {
    std::fill(table_.begin(), table_.end(), TTEntry{});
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
    return static_cast<std::uint16_t>(m.r * kBoardSize + m.c);
}

Move TranspositionTable::unpackMove(std::uint16_t packed) noexcept {
    if (packed >= static_cast<std::uint16_t>(kBoardCells)) {
        return kInvalidMove;
    }
    const int idx = static_cast<int>(packed);
    return Move{idx / kBoardSize, idx % kBoardSize};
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

    const TTEntry& entry = table_[static_cast<std::size_t>(key) & mask_];
    const TTBound bound = entry.bound();
    if (bound == TTBound::None || entry.key != key) {
        return false;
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

void TranspositionTable::store(std::uint64_t key, int score, int depth, TTBound bound,
                               Move bestMove, int ply) noexcept {
    TTEntry& entry = table_[static_cast<std::size_t>(key) & mask_];
    const std::uint8_t clampedDepth =
        static_cast<std::uint8_t>(std::clamp(depth, 0, 255));
    const std::uint16_t packedMove = packMove(bestMove);

    const TTBound existingBound = entry.bound();
    const bool sameKey = (existingBound != TTBound::None && entry.key == key);
    const bool oldGen = (existingBound != TTBound::None && entry.generation() != generation_);

    const bool shouldReplace =
        (existingBound == TTBound::None) || oldGen ||
        (sameKey && (clampedDepth >= entry.depth || bound == TTBound::Exact)) ||
        (!sameKey && clampedDepth >= entry.depth);

    if (!shouldReplace) {
        if (sameKey && entry.bestMove == kNoMove && packedMove != kNoMove) {
            entry.bestMove = packedMove;
        }
        return;
    }

    // Preserve previous best move on same key if the new store has no best move (e.g., fail-low).
    const std::uint16_t finalMove =
        (packedMove != kNoMove) ? packedMove : (sameKey ? entry.bestMove : kNoMove);

    entry.key = key;
    entry.score = static_cast<std::int32_t>(scoreToTT(score, ply));
    entry.bestMove = finalMove;
    entry.depth = clampedDepth;
    entry.boundAndGen = TTEntry::packBoundAndGen(bound, generation_);
}

double TranspositionTable::hitRate() const noexcept {
    if (probes_ == 0ULL) {
        return 0.0;
    }
    return static_cast<double>(hits_) / static_cast<double>(probes_);
}

}  // namespace omok
