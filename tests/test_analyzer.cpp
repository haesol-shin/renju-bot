#include <chrono>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "omok/cli_options.hpp"
#include "omok/game_analyzer.hpp"
#include "omok/game_engine.hpp"
#include "omok/game_io.hpp"
#include "omok/strategy_factory.hpp"

namespace {
int failures = 0;
void expect(bool condition, const char* message) {
    if (!condition) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
}
// Room 86EA, game 1: black is our bot ("0").
const std::vector<omok::Move> game1 = {
    {7,7}, {8,8}, {7,9}, {7,5}, {6,9}, {8,9}, {7,8}, {7,10},
    {8,7}, {5,10}, {6,7}, {5,7}, {9,8}, {9,6}, {5,9}, {7,6},
    {4,10}, {6,8}, {4,9}, {3,9}, {4,8}, {4,7}, {6,10}, {3,7},
    {6,11}, {4,11}, {3,10}, {2,7}, {1,7}, {8,12}, {2,11}, {5,8},
    {2,12}, {8,11}, {8,10}, {8,6}, {6,6}, {10,6}, {11,6}, {10,8},
    {6,4}, {9,7}, {11,9}, {11,5}, {12,4}, {10,7}, {10,5}, {11,8},
    {1,12}, {0,13}, {1,13}, {3,11}, {6,12}, {6,13}, {6,5}, {6,3},
    {12,9}, {10,9}, {10,10}, {9,10}, {7,12}, {12,7}
};


// Room 86EA, game 2: white is our bot ("0"). Portable copy of the supplied record.
const std::vector<omok::Move> game2 = {
    {7,7}, {6,6}, {5,7}, {6,7}, {6,8}, {8,6}, {4,6}, {7,9},
    {5,8}, {5,6}, {7,8}, {8,8}, {4,8}, {3,8}, {4,7}, {4,5},
    {6,9}, {3,4}, {2,3}, {9,6}, {7,6}, {3,6}, {4,10}, {4,9},
    {5,9}, {3,11}, {5,10}, {5,11}, {4,11}, {3,12}, {8,7}
};

void testParsing() {
    std::vector<omok::Move> moves;
    expect(omok::parseAnalysisRequest(" { \"moves\": [[7,7], [6,6]] } ", moves) &&
           moves.size() == 2 && moves[1] == omok::Move{6,6}, "parse moves");
    for (const auto* bad : {"{}", "{\"moves\":[[15,0]]}", "{\"moves\":[[7,7],[7,7]]}",
                            "{\"moves\":[[1,2],]}", "{\"moves\":[]}extra"}) {
        expect(!omok::parseAnalysisRequest(bad, moves), "reject malformed request");
    }
    omok::BotConfig config;
    std::string error;
    const char* args[] = {"bot", "--analyze", "--analyze-ms", "75", "--multipv", "4", "--threads", "1"};
    expect(omok::parseBotArgs(8, args, config, error) && config.analyze &&
           config.analyzeMs == 75 && config.multiPv == 4 && config.threads == 1,
           "analysis CLI options");
    omok::BotConfig windowed;
    const char* windowArgs[] = {"bot", "--analyze", "--analyze-from", "5", "--analyze-side", "W"};
    expect(omok::parseBotArgs(6, windowArgs, windowed, error) && windowed.analyzeFrom == 5 &&
           windowed.analyzeSide == omok::AnalyzeSide::White, "analysis window CLI options");
    for (const char* badSide : {"b", "X", ""}) {
        const char* badArgs[] = {"bot", "--analyze-side", badSide};
        expect(!omok::parseBotArgs(3, badArgs, windowed, error), "reject bad analyze-side");
    }
    const char* badFrom[] = {"bot", "--analyze-from", "226"};
    expect(!omok::parseBotArgs(3, badFrom, windowed, error), "reject analyze-from over 225");
    const char* invalid[] = {"bot", "--multipv", "0"};
    expect(!omok::parseBotArgs(3, invalid, config, error), "reject zero multipv");
}

void testDefaultProtocol() {
    omok::BotConfig config;
    const char* args[] = {"bot"};
    std::string error;
    expect(omok::parseBotArgs(1, args, config, error) && !config.analyze, "default mode unchanged");
    omok::WinChecker win;
    omok::RenjuRuleChecker renju;
    std::istringstream input("0\n");
    std::ostringstream output;
    omok::StdGameIO io(input, output);
    auto strategy = omok::StrategyFactory::create("best", {win, renju}, config);
    omok::GameEngine engine(config.ruleConfig, win, renju, io, std::move(strategy));
    expect(engine.run(config) == 0 && output.str() == "COMP, 7, 7\n", "byte-exact default protocol");
}

void testStreamAndTiming() {
    omok::BotConfig config;
    config.analyzeMs = 1;
    config.threads = 1;
    config.multiPv = 2;
    std::ostringstream request;
    request << "{\"moves\":[";
    for (std::size_t i = 0; i < game2.size(); ++i) {
        if (i != 0) request << ',';
        request << '[' << game2[i].r << ',' << game2[i].c << ']';
    }
    request << "]}\n";
    std::istringstream input(request.str());
    std::ostringstream output, errors;
    const auto start = omok::Clock::now();
    expect(omok::runGameAnalysis(input, output, errors, config) == 0 && errors.str().empty(), "full game stream");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(omok::Clock::now() - start).count();
    std::cout << "Game 2 (31 plies), --analyze-ms 1 --threads 1: " << elapsed << " ms\n";
    std::istringstream rows(output.str());
    std::string line;
    int count = 0;
    while (std::getline(rows, line)) {
        if (count == 0) expect(line.find("\"ply\":0,\"side\":\"B\"") != std::string::npos &&
                               line.find("\"book\":true") != std::string::npos, "first row index and book");
        ++count;
    }
    expect(count == 32 && output.str().ends_with("{\"done\":true}\n"), "one row per ply then done");
    std::ostringstream firstRequest;
    firstRequest << "{\"moves\":[";
    for (std::size_t i = 0; i < game1.size(); ++i) {
        if (i != 0) firstRequest << ',';
        firstRequest << '[' << game1[i].r << ',' << game1[i].c << ']';
    }
    firstRequest << "]}\n";
    std::istringstream firstInput(firstRequest.str());
    std::ostringstream firstOutput, firstError;
    expect(omok::runGameAnalysis(firstInput, firstOutput, firstError, config) == 0 &&
           firstError.str().empty(), "game 1 complete analysis");
    std::istringstream firstRows(firstOutput.str());
    count = 0;
    while (std::getline(firstRows, line)) ++count;
    expect(count == 63 && firstOutput.str().ends_with("{\"done\":true}\n"), "game 1 emits all 62 plies");
    std::istringstream bad("{\"moves\":[[20,0]]}\n");
    std::ostringstream badOutput, badError;
    expect(omok::runGameAnalysis(bad, badOutput, badError, config) == 1 &&
           badOutput.str().empty() && !badError.str().empty(), "invalid request never emits partial output");
}

void testCriticalGame2() {
    omok::BotConfig config;
    config.analyzeMs = 5000;
    config.threads = 1;
    config.multiPv = 3;
    auto analyzer = std::make_unique<omok::GameAnalyzer>(config);

    omok::Board board;
    omok::Stone side = omok::Stone::Black;
    for (std::size_t i = 0; i < 11; ++i) {
        board.makeMove(game2[i], side);
        side = omok::opposite(side);
    }
    const auto blunder = analyzer->analyze(board, side, game2[11]);
    expect(blunder.played == omok::Move{8,8} && blunder.playedAllowsForcedLoss,
           "game 2 white move 12 allows proven forced loss");
    expect(!blunder.top.empty() && blunder.top.front().move == blunder.best,
           "best move heads multipv after safety check");
    expect(!blunder.pv.empty() && blunder.pv.front() == blunder.best,
           "review continuation starts at the recommended move");
    expect(blunder.replyKind == "vcf" || blunder.replyKind == "vct", "reply kind names the proof type");
    // replyKind is the stage that found the proof: "vcf" only when the quick VCF stage (analyzeMs / 5)
    // succeeds. A slow pure VCF that only the later VCT stage finds is labelled "vct" (a budget artefact).
    expect(blunder.replyLen >= 1, "reply length is reported");
    std::ostringstream blunderJson;
    omok::writeMoveAnalysis(blunderJson, blunder);
    expect(blunderJson.str().find("\"reply_kind\":\"" + std::string(blunder.replyKind) + "\",\"reply_len\":") !=
           std::string::npos, "JSON carries reply_kind and reply_len");
    board.makeMove(game2[11], side);
    const auto win = analyzer->analyze(board, omok::Stone::Black, game2[12]);
    expect(win.forced == "win" && win.forcedLen > 0 && win.scoreBefore >= 999000,
           "game 2 black move 13 has proven forced win");
    expect(win.top.size() <= 3 && !win.top.empty() && win.top.front().move == win.best,
           "proven best heads bounded multipv");
}

void testAnalysisWindow() {
    omok::BotConfig config;
    config.analyzeMs = 1;
    config.threads = 1;
    const std::string request = "{\"moves\":[[7,7],[6,6],[7,8],[6,7],[7,9],[6,8]]}\n";
    auto plies = [&](const omok::BotConfig& cfg) {
        std::istringstream input(request);
        std::ostringstream output, errors;
        expect(omok::runGameAnalysis(input, output, errors, cfg) == 0, "windowed analysis runs");
        std::vector<std::string> rows;
        std::istringstream lines(output.str());
        for (std::string line; std::getline(lines, line);) {
            if (line.find("{\"ply\":") == 0) rows.push_back(line.substr(1, line.find(",\"best\"") - 1));
        }
        return rows;
    };
    config.analyzeFrom = 3;
    const auto from = plies(config);
    expect(from.size() == 3 && from[0].find("\"ply\":3,\"side\":\"W\"") == 0, "analyze-from skips early plies");
    config.analyzeSide = omok::AnalyzeSide::Black;
    const auto black = plies(config);
    expect(black.size() == 1 && black[0].find("\"ply\":4,\"side\":\"B\"") == 0, "analyze-side filters by color");
    config.analyzeFrom = 0;
    config.analyzeSide = omok::AnalyzeSide::White;
    const auto white = plies(config);
    expect(white.size() == 3 && white[0].find("\"ply\":1,") == 0, "ply stays an absolute index");
}

void testForbiddenAndTerminal() {
    omok::BotConfig config;
    config.analyzeMs = 1;
    config.threads = 1;
    auto analyzer = std::make_unique<omok::GameAnalyzer>(config);
    omok::Board board;
    for (int c = 3; c <= 7; ++c) board.makeMove({7,c}, omok::Stone::Black);
    const auto forbidden = analyzer->analyze(board, omok::Stone::Black, {7,8});
    expect(forbidden.forbidden && forbidden.forced != "loss" && forbidden.playedAllowsForcedLoss &&
           forbidden.scorePlayed <= -999000, "black overline sets forbidden without overwriting pre-move forced");
    omok::Board white;
    for (int c = 3; c <= 6; ++c) white.makeMove({7,c}, omok::Stone::White);
    const auto winning = analyzer->analyze(white, omok::Stone::White, {7,7});
    expect(winning.scorePlayed >= 999000 && !winning.playedAllowsForcedLoss &&
           !winning.playedMissedForcedWin && !winning.forbidden, "terminal winning move has no opponent reply");
    omok::Board race;
    for (int c = 3; c <= 6; ++c) {
        race.makeMove({7,c}, omok::Stone::White);
        race.makeMove({5,c}, omok::Stone::Black);
    }
    const auto missed = analyzer->analyze(race, omok::Stone::White, {0,0});
    expect(missed.playedAllowsForcedLoss && missed.playedMissedForcedWin,
           "declining immediate win loses initiative to opponent's immediate win");
}

void testRefutedShortlistAndImmediateLoss() {
    omok::BotConfig config;
    config.analyzeMs = 80;
    config.threads = 1;
    auto analyzer = std::make_unique<omok::GameAnalyzer>(config);
    omok::Board board;
    for (int c = 0; c < 4; ++c) board.makeMove({0,c}, omok::Stone::White);
    for (int c = 6; c <= 8; ++c) board.makeMove({7,c}, omok::Stone::White);
    // Blocking the edge four is the only shortlisted move, and it gives
    // White time to finish the other threat. No exhaustive proof was attempted.
    const auto exhausted = analyzer->analyze(board, omok::Stone::Black, {14,14});
    expect(exhausted.playedAllowsForcedLoss && exhausted.forced == "no_alternative" &&
           exhausted.forcedLen == 0, "a refuted shortlist is not a proved position loss");
    board.makeMove({7,9}, omok::Stone::White);
    const auto proved = analyzer->analyze(board, omok::Stone::Black, {14,14});
    expect(proved.forced == "loss" && proved.forcedLen == 2,
           "multiple immediate winning squares prove the position lost");
}

void testReviewRegressions() {
    omok::BotConfig config;
    config.analyzeMs = 80;
    config.threads = 1;
    config.multiPv = 3;
    auto analyzer = std::make_unique<omok::GameAnalyzer>(config);

    // A forbidden 3-3 move must not overwrite the pre-move forced state.
    {
        omok::Board b;
        const std::vector<omok::Move> seq = {
            {7,7}, {0,0}, {7,8}, {0,1}, {6,6}, {0,2}, {8,6}, {0,3}
        };
        omok::Stone s = omok::Stone::Black;
        for (const omok::Move m : seq) {
            b.makeMove(m, s);
            s = omok::opposite(s);
        }
        const auto res = analyzer->analyze(b, omok::Stone::Black, {7,6});
        expect(res.forbidden, "3-3 move marked forbidden");
        expect(res.forced != "loss", "pre-move forced state preserved");
        expect(res.playedAllowsForcedLoss && res.scorePlayed <= -999000,
               "forbidden move scored as loss");
        std::ostringstream js;
        omok::writeMoveAnalysis(js, res);
        expect(js.str().find("\"forbidden\":true") != std::string::npos,
               "JSON output contains forbidden:true");
    }

    // Ignoring an open-three win is a miss; playing the other winning end is not.
    {
        omok::Board b;
        const std::vector<omok::Move> seq = {
            {7,7}, {0,0}, {7,8}, {0,1}, {7,9}, {0,2}
        };
        omok::Stone s = omok::Stone::Black;
        for (const omok::Move m : seq) {
            b.makeMove(m, s);
            s = omok::opposite(s);
        }
        const auto missed = analyzer->analyze(b, omok::Stone::Black, {14,14});
        expect(missed.forced == "win", "open-three position has forced win");
        expect(missed.playedMissedForcedWin, "irrelevant corner move misses forced win");

        const omok::Move otherEnd = (missed.best == omok::Move{7,6}) ? omok::Move{7,10} : omok::Move{7,6};
        const auto kept = analyzer->analyze(b, omok::Stone::Black, otherEnd);
        expect(kept.forced == "win", "other end is also a forced win");
        expect(!kept.playedMissedForcedWin, "alternative winning end preserves forced win");
    }
}

void testReplyKindForPureVcf() {
    omok::BotConfig config;
    config.analyzeMs = 200;
    config.threads = 1;
    auto analyzer = std::make_unique<omok::GameAnalyzer>(config);
    omok::Board board;
    for (int c = 6; c <= 8; ++c) board.makeMove({7,c}, omok::Stone::White);
    board.makeMove({0,0}, omok::Stone::Black);
    board.makeMove({0,14}, omok::Stone::Black);
    board.makeMove({14,0}, omok::Stone::Black);
    // Ignoring an open three: White's open four is a pure VCF, found by the quick VCF stage.
    const auto res = analyzer->analyze(board, omok::Stone::Black, {14,14});
    expect(res.playedAllowsForcedLoss && res.replyKind == "vcf" && res.replyLen >= 1,
           "pure VCF refutation is labelled vcf");
}
}  // namespace

int main() {
    testParsing();
    testDefaultProtocol();
    testStreamAndTiming();
    testCriticalGame2();
    testAnalysisWindow();
    testForbiddenAndTerminal();
    testRefutedShortlistAndImmediateLoss();
    testReviewRegressions();
    testReplyKindForPureVcf();
    std::cout << "Analyzer failures: " << failures << '\n';
    return failures == 0 ? 0 : 1;
}
