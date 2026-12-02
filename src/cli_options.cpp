#include "omok/cli_options.hpp"

#include <charconv>
#include <cstdint>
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

bool applyLevelPreset(BotConfig& config, int level) noexcept {
    switch (level) {
        case 1:
            config.strategy = "greedy";
            config.maxNodes = 0ULL;
            config.enableVcf = true;
            config.enableBook = true;
            return true;
        case 2:
            config.strategy = "vcf";
            config.maxNodes = 1500ULL;
            config.enableVcf = false;
            config.enableBook = false;
            return true;
        case 3:
            config.strategy = "vcf";
            config.maxNodes = 8000ULL;
            config.enableVcf = true;
            config.enableBook = true;
            return true;
        case 4:
            config.strategy = "vcf";
            config.maxNodes = 35000ULL;
            config.enableVcf = true;
            config.enableBook = true;
            return true;
        case 5:
            config.strategy = "vcf";
            config.hardTimeMs = 1650;
            config.softTimeMs = 900;
            config.maxNodes = 0ULL;
            config.enableVcf = true;
            config.enableBook = true;
            return true;
        default:
            return false;
    }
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
