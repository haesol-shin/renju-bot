#include <charconv>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>

#include "omok/game_engine.hpp"
#include "omok/game_io.hpp"
#include "omok/game_observer.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/strategy_factory.hpp"
#include "omok/types.hpp"
#include "omok/win_checker.hpp"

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

bool parseArgs(int argc, char* argv[], omok::BotConfig& config, std::string& errMsg) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--debug") {
            config.debug = true;
        } else if (arg == "--show-board") {
            config.showBoard = true;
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

}  // namespace

int main(int argc, char* argv[]) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    omok::BotConfig config{};
    std::string parseErr;
    if (!parseArgs(argc, argv, config, parseErr)) {
        std::cerr << "ERROR: " << parseErr << '\n';
        return 1;
    }

    try {
        omok::WinChecker winChecker(config.ruleConfig);
        omok::RenjuRuleChecker renjuChecker(config.ruleConfig);
        omok::StdGameIO io(std::cin, std::cout);

        const omok::EngineDeps deps{winChecker, renjuChecker};
        auto strategy = omok::StrategyFactory::create(config.strategy, deps, config);

        omok::GameEngine engine(config.ruleConfig, winChecker, renjuChecker, io,
                                std::move(strategy));

        // Zero-arg grading mode registers NO observers to guarantee zero stdout/stderr pollution.
        if (config.debug) {
            engine.addObserver(std::make_unique<omok::StderrMetricsObserver>(std::cerr));
        }
        if (config.showBoard) {
            engine.addObserver(std::make_unique<omok::ConsoleBoardObserver>(std::cerr));
        }

        return engine.run(config);
    } catch (const std::exception& ex) {
        std::cerr << "ERROR: " << ex.what() << '\n';
        return 1;
    }
}
