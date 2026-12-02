#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "omok/types.hpp"

namespace omok {

enum class TTBound : std::uint8_t {
    None = 0,
    Exact = 1,
    Lower = 2,  // Score is a lower bound (fail-high / beta cutoff)
    Upper = 3,  // Score is an upper bound (fail-low / alpha)
};

// Lock-free 16-byte TT entry using Hyatt's XOR verification:
//   data       = score[0..31] | bestMove[32..47] | depth[48..55] | boundAndGen[56..63]
//   keyXorData = key ^ data
// Concurrent relaxed atomic reads/writes avoid C++ data races, and any torn read where
// `data` differs from the value paired with `keyXorData` fails `keyXorData ^ data == key`.
struct alignas(16) TTEntry {
    std::atomic<std::uint64_t> keyXorData{0ULL};
    std::atomic<std::uint64_t> data{0ULL};

    static constexpr std::uint8_t packBoundAndGen(TTBound b, std::uint8_t gen) noexcept {
        return static_cast<std::uint8_t>(((gen & 0x3FU) << 2U) |
                                         (static_cast<std::uint8_t>(b) & 0x03U));
    }

    static constexpr std::uint64_t packData(std::int32_t score, std::uint16_t bestMove,
                                            std::uint8_t depth,
                                            std::uint8_t boundAndGen) noexcept {
        return static_cast<std::uint64_t>(static_cast<std::uint32_t>(score)) |
               (static_cast<std::uint64_t>(bestMove) << 32U) |
               (static_cast<std::uint64_t>(depth) << 48U) |
               (static_cast<std::uint64_t>(boundAndGen) << 56U);
    }

    static constexpr std::int32_t unpackScore(std::uint64_t d) noexcept {
        return static_cast<std::int32_t>(static_cast<std::uint32_t>(d & 0xFFFFFFFFULL));
    }

    static constexpr std::uint16_t unpackBestMove(std::uint64_t d) noexcept {
        return static_cast<std::uint16_t>((d >> 32U) & 0xFFFFULL);
    }

    static constexpr std::uint8_t unpackDepth(std::uint64_t d) noexcept {
        return static_cast<std::uint8_t>((d >> 48U) & 0xFFULL);
    }

    static constexpr TTBound unpackBound(std::uint64_t d) noexcept {
        return static_cast<TTBound>((d >> 56U) & 0x03ULL);
    }

    static constexpr std::uint8_t unpackGeneration(std::uint64_t d) noexcept {
        return static_cast<std::uint8_t>((d >> 58U) & 0x3FULL);
    }
};

static_assert(sizeof(TTEntry) == 16, "TTEntry must be exactly 16 bytes");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free,
              "64-bit atomics must be lock-free for shared TT");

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

    TranspositionTable(const TranspositionTable&) = delete;
    TranspositionTable& operator=(const TranspositionTable&) = delete;
    TranspositionTable(TranspositionTable&&) = delete;
    TranspositionTable& operator=(TranspositionTable&&) = delete;

    void newGeneration() noexcept;
    void clear() noexcept;
    void resetStats() noexcept;
    void addStats(std::uint64_t probes, std::uint64_t hits) noexcept;

    bool probe(std::uint64_t key, int depth, int alpha, int beta, int ply, int& outScore,
               Move& outBestMove) noexcept;

    // Contention-free probe for multi-threaded search: updates thread-local counters only.
    bool probe(std::uint64_t key, int depth, int alpha, int beta, int ply, int& outScore,
               Move& outBestMove, std::uint64_t& localProbes,
               std::uint64_t& localHits) const noexcept;

    void store(std::uint64_t key, int score, int depth, TTBound bound, Move bestMove,
               int ply) noexcept;

    static std::uint16_t packMove(Move m) noexcept;
    static Move unpackMove(std::uint16_t packed) noexcept;
    static int scoreToTT(int score, int ply) noexcept;
    static int scoreFromTT(int score, int ply) noexcept;

    std::size_t entryCount() const noexcept { return bucketCount_ * 4U; }
    std::size_t bytesAllocated() const noexcept { return bucketCount_ * sizeof(TTBucket); }
    std::uint8_t generation() const noexcept { return generation_.load(std::memory_order_relaxed); }
    std::uint64_t probes() const noexcept { return probes_.load(std::memory_order_relaxed); }
    std::uint64_t hits() const noexcept { return hits_.load(std::memory_order_relaxed); }
    double hitRate() const noexcept;

private:
    std::unique_ptr<TTBucket[]> table_;
    std::size_t bucketCount_ = 0;
    std::size_t mask_ = 0;
    std::atomic<std::uint8_t> generation_{0};
    std::uint8_t statsCachePad_[64]{};  // Isolate atomic stats from hot read-only table_/mask_.
    std::atomic<std::uint64_t> probes_{0};
    std::atomic<std::uint64_t> hits_{0};
};

}  // namespace omok
