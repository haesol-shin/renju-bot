// Puzzle runner: loads tests/puzzles/*.txt and checks moves from the real "vcf" strategy.
//
// File format (one puzzle per file, '#' starts a comment):
//   name:   free text id
//   type:   win | avoid | forbidden
//             win       - chosen move must be legal and one of `good`
//             avoid     - chosen move must be legal and NOT in `bad`
//             forbidden - black to move; chosen move must be legal
//   expect: pass | known-fail      (default pass)
//   moves:  r,c r,c ...            (alternating, Black first; side to move follows parity)
//   good:   r,c ...                (win)
//   bad:    r,c ...                (avoid)
//   refute-vcf: true               (avoid; every bad move must allow VCF, the chosen move must not)
//
// Usage: test_puzzles [--nodes N | --production-clock [--hard MS] [--soft MS]]
//                     [--dir D] [--filter SUBSTR] [--tt MB] [--threads N]
// Env in production-clock mode: PUZZLE_HARD_MS, PUZZLE_SOFT_MS (CLI flags win).
// Exit code is non-zero only for unexpected failures (known-fail puzzles never fail the run).
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "omok/board.hpp"
#include "omok/renju_rule_checker.hpp"
#include "omok/strategy_factory.hpp"
#include "omok/vcf_search.hpp"
#include "omok/win_checker.hpp"

#ifndef PUZZLE_DIR
#define PUZZLE_DIR "tests/puzzles"
#endif

namespace {

using omok::Move;
using omok::Stone;

struct Puzzle {
    std::string file;
    std::string name;
    std::string type;
    bool knownFail = false;
    bool refuteVcf = false;
    std::vector<Move> moves;
    std::vector<Move> good;
    std::vector<Move> bad;
};

std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) {
        return {};
    }
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool parseMoves(const std::string& text, std::vector<Move>& out) {
    std::istringstream in(text);
    std::string tok;
    while (in >> tok) {
        int r = 0;
        int c = 0;
        char comma = 0;
        std::istringstream t(tok);
        if (!(t >> r >> comma >> c) || comma != ',' || !Move{r, c}.isValid()) {
            return false;
        }
        out.push_back({r, c});
    }
    return true;
}

bool loadPuzzle(const std::filesystem::path& path, Puzzle& p) {
    std::ifstream in(path);
    if (!in) {
        return false;
    }
    p.file = path.filename().string();
    p.name = p.file;
    std::string line;
    bool ok = true;
    while (std::getline(in, line)) {
        const auto hash = line.find('#');
        if (hash != std::string::npos) {
            line.erase(hash);
        }
        line = trim(line);
        if (line.empty()) {
            continue;
        }
        const auto colon = line.find(':');
        if (colon == std::string::npos) {
            ok = false;
            continue;
        }
        const std::string key = trim(line.substr(0, colon));
        const std::string val = trim(line.substr(colon + 1));
        if (key == "name") {
            p.name = val;
        } else if (key == "type") {
            p.type = val;
        } else if (key == "expect") {
            p.knownFail = (val == "known-fail");
        } else if (key == "moves") {
            ok = parseMoves(val, p.moves) && ok;
        } else if (key == "good") {
            ok = parseMoves(val, p.good) && ok;
        } else if (key == "bad") {
            ok = parseMoves(val, p.bad) && ok;
        } else if (key == "refute-vcf" && val == "true") {
            p.refuteVcf = true;
        } else {
            ok = false;
        }
    }
    const bool typeOk = p.type == "win" || p.type == "avoid" || p.type == "forbidden";
    if (p.type == "win" && p.good.empty()) ok = false;
    if (p.type == "avoid" && p.bad.empty()) ok = false;
    if (p.refuteVcf && p.type != "avoid") ok = false;
    return ok && typeOk;
}

bool contains(const std::vector<Move>& v, Move m) {
    return std::find(v.begin(), v.end(), m) != v.end();
}

int envInt(const char* name, int fallback) {
#ifdef _MSC_VER
    char* v = nullptr;
    size_t len = 0;
    if (_dupenv_s(&v, &len, name) != 0 || v == nullptr) {
        return fallback;
    }
    const int out = (*v != '\0') ? std::atoi(v) : fallback;
    std::free(v);
    return out;
#else
    const char* v = std::getenv(name);
    return (v != nullptr && *v != '\0') ? std::atoi(v) : fallback;
#endif
}

std::string fmt(Move m) { return std::to_string(m.r) + "," + std::to_string(m.c); }

}  // namespace

int main(int argc, char** argv) {
    std::string dir = PUZZLE_DIR;
    std::string filter;
    bool productionClock = false, hasNodeArg = false;
    std::optional<int> hardOverride, softOverride;
    std::uint64_t nodes = 500000ULL;
    int ttMb = 32;
    int threads = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool hasVal = i + 1 < argc;
        if (a == "--dir" && hasVal) dir = argv[++i];
        else if (a == "--filter" && hasVal) filter = argv[++i];
        else if (a == "--production-clock") productionClock = true;
        else if (a == "--hard" && hasVal) hardOverride = std::atoi(argv[++i]);
        else if (a == "--soft" && hasVal) softOverride = std::atoi(argv[++i]);
        else if (a == "--nodes" && hasVal) {
            const std::string_view val = argv[++i];
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), nodes);
            if (ec != std::errc{} || ptr != val.data() + val.size() || nodes == 0ULL) {
                std::cerr << "invalid --nodes value (expected positive integer): " << val << '\n';
                return 2;
            }
            hasNodeArg = true;
        } else if (a == "--tt" && hasVal) ttMb = std::atoi(argv[++i]);
        else if (a == "--threads" && hasVal) {
            const std::string val = argv[++i];
            int parsed = 0;
            const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), parsed);
            if (ec != std::errc{} || ptr != val.data() + val.size() || parsed < 1 || parsed > 64) {
                std::cerr << "invalid --threads value (expected 1..64): " << val << '\n';
                return 2;
            }
            threads = parsed;
        } else {
            std::cerr << "unknown/incomplete argument: " << a << '\n';
            return 2;
        }
    }
    if (productionClock ? hasNodeArg : (hardOverride || softOverride)) {
        std::cerr << "choose either --nodes or --production-clock [--hard MS] [--soft MS]\n";
        return 2;
    }
    const int hardMs = productionClock ? hardOverride.value_or(envInt("PUZZLE_HARD_MS", 1650)) : 1650;
    const int softMs = productionClock ? std::min(hardMs, softOverride.value_or(envInt("PUZZLE_SOFT_MS", 900))) : 900;
    if (!productionClock && threads == 0) threads = 1;

    std::vector<std::filesystem::path> files;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        if (e.path().extension() == ".txt") files.push_back(e.path());
    }
    if (ec || files.empty()) {
        std::cerr << "no puzzles found in " << dir << '\n';
        return 2;
    }
    std::sort(files.begin(), files.end());

    omok::BotConfig cfg{};
    cfg.hardTimeMs = hardMs;
    cfg.softTimeMs = softMs;
    cfg.ttMb = ttMb;
    if (threads > 0) {
        cfg.threads = threads;
    }
    omok::WinChecker win(cfg.ruleConfig);
    omok::RenjuRuleChecker renju(cfg.ruleConfig);
    omok::EngineDeps deps{win, renju};

    int pass = 0, fail = 0, knownFail = 0, fixed = 0, bad = 0;
    std::cout << std::left << std::setw(26) << "puzzle" << std::setw(10) << "type" << std::setw(8)
              << "move" << std::setw(7) << "ms" << std::setw(7) << "depth" << std::setw(9) << "score" << "result\n";

    for (const auto& f : files) {
        Puzzle p;
        if (!loadPuzzle(f, p)) {
            std::cout << "[BAD FORMAT] " << f.filename().string() << '\n';
            ++bad;
            continue;
        }
        if (!filter.empty() && p.name.find(filter) == std::string::npos &&
            p.file.find(filter) == std::string::npos) {
            continue;
        }
        omok::Board board;
        Stone side = Stone::Black;
        bool placed = true;
        for (const Move m : p.moves) {
            placed = board.makeMove(m, side) && placed;
            side = omok::opposite(side);
        }
        if (!placed) {
            std::cout << "[BAD POSITION] " << p.file << '\n';
            ++bad;
            continue;
        }

        auto strategy = omok::StrategyFactory::create("vcf", deps, cfg);
        omok::SearchContext ctx{};
        ctx.turnStart = omok::Clock::now();
        ctx.hardTimeMs = hardMs;
        ctx.softTimeMs = softMs;
        ctx.softDeadline = ctx.turnStart + std::chrono::milliseconds(softMs);
        ctx.deadline = ctx.turnStart + std::chrono::milliseconds(hardMs);
        ctx.turnNumber = static_cast<int>(p.moves.size()) + 1;
        ctx.maxNodes = productionClock ? 0ULL : nodes;
        ctx.useTimeLimit = productionClock;
        if (threads > 0) {
            ctx.threads = threads;
        }
        const auto t0 = omok::Clock::now();
        const omok::SearchResult res = strategy->chooseMove(board, side, ctx);
        const int ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(omok::Clock::now() - t0).count());

        const bool legal = res.move.isValid() && board.isEmpty(res.move) &&
                           !renju.isForbidden(board, res.move, side);
        bool ok = legal && (p.type != "win" || contains(p.good, res.move)) &&
                  (p.type != "avoid" || !contains(p.bad, res.move));
        if (ok && p.refuteVcf) {
            omok::VcfSearcher solver(win, renju);
            const omok::VcfLimits limits{omok::VcfSearcher::kMaxVcfPlies, {}, 1000000ULL};
            auto opponentProofAfter = [&](Move m) {
                solver.newTurn();
                board.makeMove(m, side);
                const auto proof = solver.findWinningVcfInPlace(board, omok::opposite(side), limits);
                board.unmakeMove();
                return proof;
            };
            const auto chosenProof = opponentProofAfter(res.move);
            ok = !chosenProof.found && !chosenProof.nodeLimitHit;
            for (const Move m : p.bad) {
                ok = ok && board.isEmpty(m) && !renju.isForbidden(board, m, side) &&
                     opponentProofAfter(m).found;
            }
        }
        const bool overTime = productionClock && ms > hardMs + 150;
        if (overTime) ok = false;

        std::string verdict;
        if (ok && p.knownFail) {
            verdict = "FIXED (remove known-fail)";
            ++fixed;
            ++pass;
        } else if (ok) {
            verdict = "PASS";
            ++pass;
        } else if (p.knownFail) {
            verdict = overTime ? "KNOWN-FAIL (time)" : "KNOWN-FAIL";
            ++knownFail;
        } else {
            verdict = overTime ? "FAIL (time)" : "FAIL";
            ++fail;
        }
        std::cout << std::left << std::setw(26) << p.name << std::setw(10) << p.type
                  << std::setw(8) << fmt(res.move) << std::setw(7) << ms << std::setw(7)
                  << res.stats.depth << std::setw(9) << res.stats.score << verdict << '\n';
    }

    std::cout << "pass=" << pass << " (fixed=" << fixed << ") fail=" << fail
              << " known-fail=" << knownFail << " bad=" << bad << '\n';
    return (fail == 0 && bad == 0) ? 0 : 1;
}
