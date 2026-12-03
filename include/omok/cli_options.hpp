#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "omok/types.hpp"

namespace omok {

struct StrengthParams {
    std::uint64_t maxNodes = 0ULL;
    bool enableVcf = true;
    bool enableBook = true;
    bool enablePonder = true;
    int threads = 1;
    int rootTopK = 1;
    double rootTemp = 0.0;
    double missFourBlockProb = 0.0;
};

// Fixed --strength anchor points for --level 1..5 (calibrated from tools/ladder_ratings.json).
inline constexpr std::array<int, 5> kLevelStrengths = {0, 30, 51, 90, 100};

// Computes continuous strength parameters for `strength` in 0..100 (clamped).
// 100 reproduces the full engine (1650ms hard, 900ms soft, unlimited nodes, default threads,
// deterministic root selection, VCF/VCT & book enabled).
StrengthParams computeStrengthParams(int strength) noexcept;

// Applies continuous strength knob `strength` (0..100) to `config`. Returns false if out of range.
bool applyStrengthPreset(BotConfig& config, int strength) noexcept;

// Applies a difficulty preset (--level 1..5) mapped to fixed --strength points.
// Returns false if `level` is outside 1..5.
bool applyLevelPreset(BotConfig& config, int level) noexcept;

// Parses extended CLI options (--strategy, --time-ms, --soft-time-ms, --tt-mb, --threads,
// --nodes, --strength, --seed, --level, --opening, --no-book, --no-ponder, --debug, --show-board)
// into `config` in argument order (later options override earlier ones). On failure returns false
// and sets `errMsg`.
// Analysis mode: --analyze, --analyze-ms 1..30000 (wall clock), --multipv 1..225,
// --analyze-from 0..225 (first analyzed ply), --analyze-side B|W|both. With --nodes N the analysis
// is reproducible: one thread, node caps instead of the clock.
bool parseBotArgs(int argc, const char* const argv[], BotConfig& config, std::string& errMsg);

}  // namespace omok
