#pragma once

#include <string>

#include "omok/types.hpp"

namespace omok {

// Applies a tutee difficulty preset (EXP-009c). Returns false if `level` is outside 1..5.
//   1: greedy
//   2: vcf, --nodes 1500, VCF/VCT off, book off
//   3: vcf, --nodes 8000
//   4: vcf, --nodes 35000
//   5: vcf, full 2.0 s power (hard 1650 ms, soft 900 ms, no node cap)
bool applyLevelPreset(BotConfig& config, int level) noexcept;

// Parses extended CLI options (--strategy, --time-ms, --soft-time-ms, --tt-mb, --threads,
// --nodes, --level, --opening, --no-book, --debug, --show-board) into `config` in argument order
// (later options override earlier ones, e.g. `--level 3 --nodes 500` keeps 500 nodes). On failure
// returns false and sets `errMsg`.
// Analysis mode: --analyze, --analyze-ms 1..30000, --multipv 1..225.
bool parseBotArgs(int argc, const char* const argv[], BotConfig& config, std::string& errMsg);

}  // namespace omok
