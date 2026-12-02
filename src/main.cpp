#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <string>

#include "omok/cli_options.hpp"
#include "omok/game_engine.hpp"
#include "omok/game_analyzer.hpp"
#include "omok/game_io.hpp"
#include "omok/game_observer.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/strategy_factory.hpp"
#include "omok/types.hpp"
#include "omok/win_checker.hpp"

int main(int argc, char* argv[]) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    omok::BotConfig config{};
    std::string parseErr;
    if (!omok::parseBotArgs(argc, argv, config, parseErr)) {
        std::cerr << "ERROR: " << parseErr << '\n';
        return 1;
    }

    try {
        if (config.analyze) {
            return omok::runGameAnalysis(std::cin, std::cout, std::cerr, config);
        }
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
