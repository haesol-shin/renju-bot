#include "omok/cli_options.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>
#include <system_error>

namespace omok {

namespace {

bool parseCliInt(std::string_view text, int minVal, int maxVal, int& outVal) noexcept {
    if (text.empty()) {
        return false;
    }
    int parsed = 0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    if (parsed < minVal || parsed > maxVal) {
        return false;
    }
    outVal = parsed;
    return true;
}

bool parseCliUint64(std::string_view text, std::uint64_t minVal, std::uint64_t maxVal,
                    std::uint64_t& outVal) noexcept {
    if (text.empty()) {
        return false;
    }
    std::uint64_t parsed = 0ULL;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    if (parsed < minVal || parsed > maxVal) {
        return false;
    }
    outVal = parsed;
    return true;
}

}  // namespace

StrengthParams computeStrengthParams(int strength) noexcept {
    const int s = std::clamp(strength, 0, 100);
    StrengthParams p{};
    if (s == 100) {
        p.maxNodes = 0ULL;
        p.enableVcf = true;
        p.enableBook = true;
        p.enablePonder = true;
        p.threads = defaultThreadCount();
        p.rootTopK = 1;
        p.rootTemp = 0.0;
        p.missFourBlockProb = 0.0;
        return p;
    }

    const double frac = static_cast<double>(s) / 99.0;
    // Log-interpolated node budget: 25 nodes at s=0 up to 200,000 nodes at s=99.
    const double nodesD = 25.0 * std::pow(8000.0, frac);
    p.maxNodes = static_cast<std::uint64_t>(std::max<long long>(1LL, std::llround(nodesD)));
    p.enableVcf = (s >= 55);
    p.enableBook = (s >= 40);
    p.enablePonder = false;
    p.threads = 1;
    p.rootTopK = std::clamp(10 - (s * 9) / 100, 2, 10);
    // Exponentially decaying softmax temperature: 6000 at s=0 down to 10 at s=99.
    p.rootTemp = 6000.0 * std::pow(1.0 / 600.0, frac);
    // Human-like mistake: probability of missing an opponent's 4-in-a-row defense.
    if (s < 45) {
        const double x = static_cast<double>(45 - s) / 45.0;
        p.missFourBlockProb = 0.45 * x * x;
    } else {
        p.missFourBlockProb = 0.0;
    }
    return p;
}

bool applyStrengthPreset(BotConfig& config, int strength) noexcept {
    if (strength < 0 || strength > 100) {
        return false;
    }
    const StrengthParams p = computeStrengthParams(strength);
    config.strength = strength;
    config.strategy = "vcf";
    config.maxNodes = p.maxNodes;
    config.enableVcf = p.enableVcf;
    config.enableBook = p.enableBook;
    config.enablePonder = p.enablePonder;
    config.threads = p.threads;
    config.rootTopK = p.rootTopK;
    config.rootTemp = p.rootTemp;
    config.missFourBlockProb = p.missFourBlockProb;
    if (strength == 100) {
        config.hardTimeMs = 1650;
        config.softTimeMs = 900;
    }
    return true;
}

bool applyLevelPreset(BotConfig& config, int level) noexcept {
    if (level < 1 || level > 5) {
        return false;
    }
    return applyStrengthPreset(config, kLevelStrengths[static_cast<std::size_t>(level - 1)]);
}

bool parseBotArgs(int argc, const char* const argv[], BotConfig& config, std::string& errMsg) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--debug") {
            config.debug = true;
        } else if (arg == "--analyze") {
            config.analyze = true;
        } else if (arg == "--analyze-ms") {
            if (i + 1 >= argc || !parseCliInt(argv[++i], 1, 30000, config.analyzeMs)) {
                errMsg = "invalid value for --analyze-ms (expected 1..30000)";
                return false;
            }
        } else if (arg == "--analyze-from") {
            if (i + 1 >= argc || !parseCliInt(argv[++i], 0, kBoardCells, config.analyzeFrom)) {
                errMsg = "invalid value for --analyze-from (expected 0..225)";
                return false;
            }
        } else if (arg == "--analyze-side") {
            const std::string_view value = i + 1 < argc ? std::string_view(argv[++i]) : std::string_view();
            if (value == "B") {
                config.analyzeSide = AnalyzeSide::Black;
            } else if (value == "W") {
                config.analyzeSide = AnalyzeSide::White;
            } else if (value == "both") {
                config.analyzeSide = AnalyzeSide::Both;
            } else {
                errMsg = "invalid value for --analyze-side (expected B, W or both)";
                return false;
            }
        } else if (arg == "--multipv") {
            if (i + 1 >= argc || !parseCliInt(argv[++i], 1, kBoardCells, config.multiPv)) {
                errMsg = "invalid value for --multipv (expected 1..225)";
                return false;
            }
        } else if (arg == "--show-board") {
            config.showBoard = true;
        } else if (arg == "--no-book") {
            config.enableBook = false;
        } else if (arg == "--no-ponder") { config.enablePonder = false;
        } else if (arg == "--level") {
            int level = 0;
            if (i + 1 >= argc || !parseCliInt(argv[++i], 1, 5, level) ||
                !applyLevelPreset(config, level)) {
                errMsg = "invalid value for --level (expected 1..5)";
                return false;
            }
        } else if (arg == "--strength") {
            int strength = 100;
            if (i + 1 >= argc || !parseCliInt(argv[++i], 0, 100, strength) ||
                !applyStrengthPreset(config, strength)) {
                errMsg = "invalid value for --strength (expected 0..100)";
                return false;
            }
        } else if (arg == "--seed") {
            if (i + 1 >= argc ||
                !parseCliUint64(argv[++i], 0ULL, std::numeric_limits<std::uint64_t>::max(),
                                config.seed)) {
                errMsg = "invalid value for --seed (expected uint64)";
                return false;
            }
        } else if (arg == "--strategy") {
            if (i + 1 >= argc) {
                errMsg = "missing value for --strategy";
                return false;
            }
            config.strategy = argv[++i];
        } else if (arg == "--time-ms") {
            if (i + 1 >= argc || !parseCliInt(argv[++i], 50, 30000, config.hardTimeMs)) {
                errMsg = "invalid value for --time-ms (expected 50..30000)";
                return false;
            }
        } else if (arg == "--soft-time-ms") {
            if (i + 1 >= argc || !parseCliInt(argv[++i], 10, 30000, config.softTimeMs)) {
                errMsg = "invalid value for --soft-time-ms (expected 10..30000)";
                return false;
            }
        } else if (arg == "--tt-mb") {
            if (i + 1 >= argc || !parseCliInt(argv[++i], 1, 1024, config.ttMb)) {
                errMsg = "invalid value for --tt-mb (expected 1..1024)";
                return false;
            }
        } else if (arg == "--threads") {
            if (i + 1 >= argc || !parseCliInt(argv[++i], 1, 64, config.threads)) {
                errMsg = "invalid value for --threads (expected 1..64)";
                return false;
            }
        } else if (arg == "--nodes") {
            if (i + 1 >= argc ||
                !parseCliUint64(argv[++i], 0ULL, 1000000000ULL, config.maxNodes)) {
                errMsg = "invalid value for --nodes (expected 0..1000000000)";
                return false;
            }
        } else if (arg == "--opening") {
            if (i + 1 >= argc) {
                errMsg = "missing value for --opening";
                return false;
            }
            config.opening = argv[++i];
        } else {
            errMsg = "unknown option: " + std::string(arg);
            return false;
        }
    }

    if (config.softTimeMs > config.hardTimeMs) {
        config.softTimeMs = config.hardTimeMs;
    }
    return true;
}

}  // namespace omok
