#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "omok/game_engine.hpp"
#include "omok/game_io.hpp"
#include "omok/game_observer.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/strategy_factory.hpp"
#include "omok/win_checker.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void check(bool condition, const char* expr, int line) {
    if (condition) {
        ++gPassed;
    } else {
        ++gFailed;
        std::cerr << "[FAIL] test_protocol.cpp:" << line << " -> " << expr << '\n';
    }
}

#define EXPECT(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

class ScriptedMockIO : public omok::IGameIO {
public:
    std::vector<int> firstInputs;
    std::vector<std::pair<omok::IoStatus, omok::Move>> moveInputs;
    std::vector<omok::Move> compMoves;
    std::vector<std::string> errors;
    std::vector<std::string> gameOvers;

    omok::IoStatus readFirstPlayer(int& outFirst) override {
        if (firstIdx_ >= firstInputs.size()) {
            return omok::IoStatus::Eof;
        }
        const int v = firstInputs[firstIdx_++];
        if (v != 0 && v != 1) {
            return omok::IoStatus::Invalid;
        }
        outFirst = v;
        return omok::IoStatus::Ok;
    }

    omok::IoStatus readPlayerMove(omok::Move& outMove, std::string& errMsg) override {
        if (moveIdx_ >= moveInputs.size()) {
            return omok::IoStatus::Eof;
        }
        const auto [status, move] = moveInputs[moveIdx_++];
        if (status == omok::IoStatus::Invalid) {
            errMsg = "mock invalid";
            return omok::IoStatus::Invalid;
        }
        outMove = move;
        return status;
    }

    void writeCompMove(omok::Move m) override { compMoves.push_back(m); }
    void writeError(std::string_view msg) override { errors.emplace_back(msg); }
    void writeGameOver(std::string_view resultMsg) override { gameOvers.emplace_back(resultMsg); }

private:
    std::size_t firstIdx_ = 0;
    std::size_t moveIdx_ = 0;
};

void testFirstPlayerParsing() {
    int first = -1;
    EXPECT(omok::StdGameIO::parseFirstPlayerLine("0", first) && first == 0);
    EXPECT(omok::StdGameIO::parseFirstPlayerLine("1", first) && first == 1);
    EXPECT(omok::StdGameIO::parseFirstPlayerLine("  0 \r\n", first) && first == 0);
    EXPECT(omok::StdGameIO::parseFirstPlayerLine("first: 0", first) && first == 0);
    EXPECT(omok::StdGameIO::parseFirstPlayerLine("FIRST: 1\r", first) && first == 1);
    EXPECT(omok::StdGameIO::parseFirstPlayerLine("First, 0", first) && first == 0);
    EXPECT(omok::StdGameIO::parseFirstPlayerLine("first 1", first) && first == 1);

    EXPECT(!omok::StdGameIO::parseFirstPlayerLine("", first));
    EXPECT(!omok::StdGameIO::parseFirstPlayerLine("2", first));
    EXPECT(!omok::StdGameIO::parseFirstPlayerLine("-1", first));
    EXPECT(!omok::StdGameIO::parseFirstPlayerLine("0a", first));
    EXPECT(!omok::StdGameIO::parseFirstPlayerLine("first: 2", first));
    EXPECT(!omok::StdGameIO::parseFirstPlayerLine("first: 0a", first));
    EXPECT(!omok::StdGameIO::parseFirstPlayerLine("firstx: 0", first));
    EXPECT(!omok::StdGameIO::parseFirstPlayerLine("abc", first));
}

void testPlayerMoveParsing() {
    omok::Move m{};
    std::string err;

    EXPECT(omok::StdGameIO::parsePlayerMoveLine("PLAYER, 7, 7", m, err) && m == omok::Move{7, 7});
    EXPECT(omok::StdGameIO::parsePlayerMoveLine("PLAYER: 7, 8", m, err) && m == omok::Move{7, 8});
    EXPECT(omok::StdGameIO::parsePlayerMoveLine("player,0,14\r\n", m, err) &&
           m == omok::Move{0, 14});
    EXPECT(omok::StdGameIO::parsePlayerMoveLine("  PlAyEr :  3 , 11 \r", m, err) &&
           m == omok::Move{3, 11});

    EXPECT(!omok::StdGameIO::parsePlayerMoveLine("PLAYER, 7a, 7", m, err));
    EXPECT(!omok::StdGameIO::parsePlayerMoveLine("PLAYER, 7, 7b", m, err));
    EXPECT(!omok::StdGameIO::parsePlayerMoveLine("PLAYER, 7, 7, 7", m, err));
    EXPECT(!omok::StdGameIO::parsePlayerMoveLine("PLAYER 7, 7", m, err));
    EXPECT(!omok::StdGameIO::parsePlayerMoveLine("PLAYER, 9999999999999999, 7", m, err));
    EXPECT(!omok::StdGameIO::parsePlayerMoveLine("COMP, 7, 7", m, err));
    EXPECT(!omok::StdGameIO::parsePlayerMoveLine("", m, err));
}

void testEngineStreamEndToEndAndErrorRecovery() {
    omok::BotConfig cfg{};
    cfg.strategy = "greedy";

    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};

    // Invalid first input -> valid first: 1 -> bad syntax -> OOB -> valid -> duplicate -> EOF.
    std::istringstream in(
        "bad\n"
        "first: 1\r\n"
        "PLAYER, 7a, 7\n"
        "PLAYER, 15, 0\n"
        "player: 7, 7\r\n"
        "PLAYER, 7, 7\n");
    std::ostringstream out;
    omok::StdGameIO io(in, out);

    auto strategy = omok::StrategyFactory::create("greedy", deps, cfg);
    omok::GameEngine engine(cfg.ruleConfig, win, renju, io, std::move(strategy));

    const int rc = engine.run(cfg);
    EXPECT(rc == 0);

    const std::string output = out.str();
    EXPECT(output.find("ERROR: invalid first-player input\n") != std::string::npos);
    EXPECT(output.find("ERROR: invalid integer coordinate\n") != std::string::npos);
    EXPECT(output.find("ERROR: move out of bounds\n") != std::string::npos);
    EXPECT(output.find("COMP, ") != std::string::npos);
    EXPECT(output.find("ERROR: cell already occupied\n") != std::string::npos);
}

void testEngineBotFirstAndEof() {
    omok::BotConfig cfg{};
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};

    std::istringstream in("0\n");
    std::ostringstream out;
    omok::StdGameIO io(in, out);

    auto strategy = omok::StrategyFactory::create("best", deps, cfg);
    omok::GameEngine engine(cfg.ruleConfig, win, renju, io, std::move(strategy));

    EXPECT(engine.run(cfg) == 0);
    EXPECT(out.str() == "COMP, 7, 7\n");
}

void testEngineBlackForbiddenForfeit() {
    omok::BotConfig cfg{};
    // Preload 4 moves so Black has two open-3 seeds at (7,5),(7,6) and (5,7),(6,7),
    // and White has stones far away at (0,0),(0,1),(0,2),(0,3) -> wait, 4 White stones would win!
    // Put White stones scattered at (0,0), (0,14), (14,0), (14,14).
    // Opening order: B(7,5), W(0,0), B(7,6), W(0,14), B(5,7), W(14,0), B(6,7), W(14,14).
    // 8 moves => next turn is Black (moveCount % 2 == 0).
    cfg.opening = "7,5;0,0;7,6;0,14;5,7;14,0;6,7;14,14";

    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};

    ScriptedMockIO mockIo;
    mockIo.firstInputs = {1};  // Human is Black, Bot is White.
    mockIo.moveInputs = {{omok::IoStatus::Ok, omok::Move{7, 7}}};  // 3-3 forbidden!

    auto strategy = omok::StrategyFactory::create("greedy", deps, cfg);
    omok::GameEngine engine(cfg.ruleConfig, win, renju, mockIo, std::move(strategy));

    EXPECT(engine.run(cfg) == 0);
    EXPECT(mockIo.gameOvers.size() == 1);
    EXPECT(mockIo.gameOvers[0] == "WHITE WIN (BLACK FORBIDDEN: DOUBLE_THREE)");
}

void testEngineOpeningInjection() {
    omok::BotConfig cfg{};
    cfg.opening = "7,7;7,8;8,8";  // 3 moves: B(7,7), W(7,8), B(8,8). Next turn is White.

    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};

    ScriptedMockIO mockIo;
    mockIo.firstInputs = {1};  // Human=Black, Bot=White -> Bot moves immediately on turn 4!
    // No player moves after -> clean EOF.

    auto strategy = omok::StrategyFactory::create("greedy", deps, cfg);
    omok::GameEngine engine(cfg.ruleConfig, win, renju, mockIo, std::move(strategy));

    EXPECT(engine.run(cfg) == 0);
    EXPECT(mockIo.compMoves.size() == 1);
    EXPECT(engine.board().moveCount() == 4);
    EXPECT(engine.board().at(7, 7) == omok::Stone::Black);
    EXPECT(engine.board().at(7, 8) == omok::Stone::White);
    EXPECT(engine.board().at(8, 8) == omok::Stone::Black);
}

void testDebugMetricsJsonBoundarySafety() {
    omok::SearchStats stats{};
    stats.turn = 1;
    stats.timeMs = 0;  // Zero-ms boundary check (must NOT divide by zero or emit NaN/Infinity).
    stats.depth = 1;
    stats.nodes = 1;
    stats.nps = 0;
    stats.candidates = 1;
    stats.score = 42;
    stats.vcf = false;
    stats.ttHitRate = std::numeric_limits<double>::quiet_NaN();

    const std::string json =
        omok::StderrMetricsObserver::formatMetricsJson({7, 7}, omok::Stone::Black, stats);

    EXPECT(json.find('\n') == std::string::npos);
    EXPECT(json.find("\"type\":\"search_metrics\"") != std::string::npos);
    EXPECT(json.find("\"time_ms\":0") != std::string::npos);
    EXPECT(json.find("\"nps\":1") != std::string::npos);
    EXPECT(json.find("\"tt_hit_rate\":0.0") != std::string::npos);
    EXPECT(json.find("\"pv\":[]") != std::string::npos);
    EXPECT(json.find("\"top_moves\":[]") != std::string::npos);
    EXPECT(json.find("NaN") == std::string::npos);
    EXPECT(json.find("nan") == std::string::npos);
    EXPECT(json.find("inf") == std::string::npos);
}

}  // namespace

int main() {
    testFirstPlayerParsing();
    testPlayerMoveParsing();
    testEngineStreamEndToEndAndErrorRecovery();
    testEngineBotFirstAndEof();
    testEngineBlackForbiddenForfeit();
    testEngineOpeningInjection();
    testDebugMetricsJsonBoundarySafety();

    std::cout << "test_protocol: " << gPassed << " passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
