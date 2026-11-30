#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "omok/types.hpp"

namespace omok {

enum class TTBound : std::uint8_t {
    None = 0,
    Exact = 1,
    Lower = 2,  // Score is a lower bound (fail-high / beta cutoff)
    Upper = 3,  // Score is an upper bound (fail-low / alpha)
};

struct alignas(16) TTEntry {
    std::uint64_t key = 0;
    std::int32_t score = 0;
    std::uint16_t bestMove = 0xFFFFU;
    std::uint8_t depth = 0;
    std::uint8_t boundAndGen = 0;

    constexpr TTBound bound() const noexcept {
        return static_cast<TTBound>(boundAndGen & 0x03U);
    }

    constexpr std::uint8_t generation() const noexcept {
        return static_cast<std::uint8_t>((boundAndGen >> 2U) & 0x3FU);
    }

    static constexpr std::uint8_t packBoundAndGen(TTBound b, std::uint8_t gen) noexcept {
        return static_cast<std::uint8_t>(((gen & 0x3FU) << 2U) |
                                         (static_cast<std::uint8_t>(b) & 0x03U));
    }
};

static_assert(sizeof(TTEntry) == 16, "TTEntry must be exactly 16 bytes");

struct alignas(64) TTBucket {
    std::array<TTEntry, 4> entries{};
};

static_assert(sizeof(TTBucket) == 64, "TTBucket must be exactly 64 bytes");

class TranspositionTable {
public:
    static constexpr std::size_t kDefaultSizeMb = 32U;
    static constexpr std::uint16_t kNoMove = 0xFFFFU;
    static constexpr int kMateScore = 1000000;
    static constexpr int kMateThreshold = 900000;

    // Allocates power-of-two bucket table sized <= sizeMb MB and pre-touches every page once.
    explicit TranspositionTable(std::size_t sizeMb = kDefaultSizeMb);

    void newGeneration() noexcept;
    void clear() noexcept;
    void resetStats() noexcept;

    bool probe(std::uint64_t key, int depth, int alpha, int beta, int ply, int& outScore,
               Move& outBestMove) noexcept;

    void store(std::uint64_t key, int score, int depth, TTBound bound, Move bestMove,
               int ply) noexcept;

    static std::uint16_t packMove(Move m) noexcept;
    static Move unpackMove(std::uint16_t packed) noexcept;
    static int scoreToTT(int score, int ply) noexcept;
    static int scoreFromTT(int score, int ply) noexcept;

    std::size_t entryCount() const noexcept { return table_.size() * 4U; }
    std::size_t bytesAllocated() const noexcept { return table_.size() * sizeof(TTBucket); }
    std::uint8_t generation() const noexcept { return generation_; }
    std::uint64_t probes() const noexcept { return probes_; }
    std::uint64_t hits() const noexcept { return hits_; }
    double hitRate() const noexcept;

private:
    std::vector<TTBucket> table_;
    std::size_t mask_ = 0;
    std::uint8_t generation_ = 0;
    std::uint64_t probes_ = 0;
    std::uint64_t hits_ = 0;
};

}  // namespace omok
