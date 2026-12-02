#include "omok/game_engine.hpp"

#include <cctype>
#include <charconv>
#include <chrono>
#include <iostream>
#include <string>
#include <utility>

namespace omok {

namespace {

std::string_view trimOpeningToken(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front())) != 0) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back())) != 0) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool parseStrictCoord(std::string_view token, int& out) noexcept {
    token = trimOpeningToken(token);
    if (token.empty()) {
        return false;
    }
    int parsed = 0;
    const char* begin = token.data();
    const char* end = token.data() + token.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    out = parsed;
    return true;
}

std::string makeWinMessage(Stone winner) {
    return std::string(toString(winner)) + " WIN";
}

std::string makeForbiddenLossMessage(Stone offender, ForbiddenType forbidden) {
    const Stone winner = opposite(offender);
    return std::string(toString(winner)) + " WIN (" + std::string(toString(offender)) +
           " FORBIDDEN: " + std::string(toString(forbidden)) + ")";
}

}  // namespace

GameEngine::GameEngine(RuleConfig ruleConfig, const WinChecker& winChecker,
                       const RenjuRuleChecker& renjuChecker, IGameIO& io,
                       std::unique_ptr<IMoveStrategy> strategy)
    : ruleConfig_(ruleConfig),
      winChecker_(winChecker),
      renjuChecker_(renjuChecker),
      io_(io),
      strategy_(std::move(strategy)) {}

void GameEngine::addObserver(std::unique_ptr<IGameObserver> observer) {
    if (observer) {
        observers_.push_back(std::move(observer));
    }
}

bool GameEngine::parseOpeningMoves(std::string_view openingSpec, std::vector<Move>& outMoves,
                                   std::string& errMsg) {
    outMoves.clear();
    openingSpec = trimOpeningToken(openingSpec);
    if (openingSpec.empty()) {
        return true;
    }

    std::size_t start = 0;
    while (start < openingSpec.size()) {
        std::size_t sep = openingSpec.find(';', start);
        if (sep == std::string_view::npos) {
            sep = openingSpec.size();
        }
        const std::string_view item = trimOpeningToken(openingSpec.substr(start, sep - start));
        if (!item.empty()) {
            const std::size_t comma = item.find(',');
            if (comma == std::string_view::npos ||
                item.find(',', comma + 1) != std::string_view::npos) {
                errMsg = "invalid opening move syntax";
                return false;
            }
            int r = -1;
            int c = -1;
            if (!parseStrictCoord(item.substr(0, comma), r) ||
                !parseStrictCoord(item.substr(comma + 1), c)) {
                errMsg = "invalid opening move integer";
                return false;
            }
            const Move m{r, c};
            if (!Board::isInBounds(m)) {
                errMsg = "opening move out of bounds";
                return false;
            }
            outMoves.push_back(m);
        }
        start = sep + 1;
    }
    return true;
}

void GameEngine::notifyGameStart(Stone botStone, Stone humanStone) {
    for (auto& observer : observers_) {
        observer->onGameStart(botStone, humanStone);
    }
}

void GameEngine::notifyMovePlayed(Move move, Stone stone, const SearchStats* stats) {
    for (auto& observer : observers_) {
        observer->onMovePlayed(board_, move, stone, stats);
    }
}

void GameEngine::notifyInvalidInput(std::string_view reason) {
    for (auto& observer : observers_) {
        observer->onInvalidInput(reason);
    }
}

void GameEngine::notifyGameOver(std::string_view resultMsg) {
    for (auto& observer : observers_) {
        observer->onGameOver(board_, resultMsg);
    }
}

Move GameEngine::ensureLegalBotMove(Move proposed, Stone botStone) const {
    if (Board::isInBounds(proposed) && board_.isEmpty(proposed) &&
        !renjuChecker_.isForbidden(board_, proposed, botStone)) {
        return proposed;
    }

    // Belt-and-suspenders fallback: pick any legal empty cell on the board.
    for (int r = 0; r < Board::kSize; ++r) {
        for (int c = 0; c < Board::kSize; ++c) {
            const Move m{r, c};
            if (board_.isEmpty(m) && !renjuChecker_.isForbidden(board_, m, botStone)) {
                return m;
            }
        }
    }

    // Extreme fallback: return first empty cell if all remaining empty cells are forbidden.
    for (int r = 0; r < Board::kSize; ++r) {
        for (int c = 0; c < Board::kSize; ++c) {
            if (board_.isEmpty(r, c)) {
                return Move{r, c};
            }
        }
    }
    return kInvalidMove;
}

int GameEngine::run(const BotConfig& config) {
    board_.clear();

    // 1. Apply optional --opening initial moves before starting the turn loop.
    if (!config.opening.empty()) {
        std::vector<Move> openingMoves;
        std::string openErr;
        if (!parseOpeningMoves(config.opening, openingMoves, openErr)) {
            io_.writeError(openErr);
            notifyInvalidInput(openErr);
            return 1;
        }
        Stone openingTurn = ruleConfig_.firstMoverStone;
        for (const Move m : openingMoves) {
            if (!board_.isEmpty(m)) {
                io_.writeError("duplicate opening move");
                notifyInvalidInput("duplicate opening move");
                return 1;
            }
            if (renjuChecker_.isForbidden(board_, m, openingTurn)) {
                io_.writeError("forbidden opening move");
                notifyInvalidInput("forbidden opening move");
                return 1;
            }
            board_.makeMove(m, openingTurn);
            if (winChecker_.checkWin(board_, m, openingTurn)) {
                io_.writeError("opening already terminates game");
                notifyInvalidInput("opening already terminates game");
                return 1;
            }
            openingTurn = opposite(openingTurn);
        }
    }

    // 2. Read first-player designation (0 = bot plays firstMoverStone, 1 = player plays firstMoverStone).
    int firstPlayer = -1;
    while (true) {
        const IoStatus st = io_.readFirstPlayer(firstPlayer);
        if (st == IoStatus::Eof) {
            return 0;
        }
        if (st == IoStatus::Ok) {
            break;
        }
        io_.writeError("invalid first-player input");
        notifyInvalidInput("invalid first-player input");
    }

    const Stone botStone =
        (firstPlayer == 0) ? ruleConfig_.firstMoverStone : opposite(ruleConfig_.firstMoverStone);
    const Stone humanStone = opposite(botStone);
    notifyGameStart(botStone, humanStone);

    Stone currentTurn = (board_.moveCount() % 2 == 0) ? ruleConfig_.firstMoverStone
                                                      : opposite(ruleConfig_.firstMoverStone);

    // Anchor turnStart immediately for the first bot turn if the bot moves next.
    TimePoint turnStart = Clock::now();

    // 3. Main game loop.
    while (true) {
        if (board_.isFull()) {
            io_.writeGameOver("DRAW");
            notifyGameOver("DRAW");
            return 0;
        }

        if (currentTurn == botStone) {
            SearchContext ctx{};
            ctx.turnStart = turnStart;
            ctx.hardTimeMs = config.hardTimeMs;
            ctx.softTimeMs = config.softTimeMs;
            ctx.threads = config.threads;
            ctx.softDeadline = turnStart + std::chrono::milliseconds(config.softTimeMs);
            ctx.deadline = turnStart + std::chrono::milliseconds(config.hardTimeMs);
            ctx.maxNodes = config.maxNodes;
            ctx.enableVcf = config.enableVcf;
            ctx.enableBook = config.enableBook;
            ctx.rootTemp = config.rootTemp;
            ctx.rootTopK = config.rootTopK;
            ctx.missFourBlockProb = config.missFourBlockProb;
            ctx.seed = config.seed;
            ctx.turnNumber = board_.moveCount() + 1;

            SearchResult searchResult = strategy_->chooseMove(board_, botStone, ctx);
            const Move chosen = ensureLegalBotMove(searchResult.move, botStone);
            if (!Board::isInBounds(chosen) || !board_.makeMove(chosen, botStone)) {
                io_.writeGameOver("DRAW");
                notifyGameOver("DRAW");
                return 0;
            }

            io_.writeCompMove(chosen);
            notifyMovePlayed(chosen, botStone, &searchResult.stats);

            if (winChecker_.checkWin(board_, chosen, botStone)) {
                const std::string msg = makeWinMessage(botStone);
                io_.writeGameOver(msg);
                notifyGameOver(msg);
                return 0;
            }
            if (board_.isFull()) {
                io_.writeGameOver("DRAW");
                notifyGameOver("DRAW");
                return 0;
            }

            if (config.enablePonder) {
                const auto& pv = searchResult.stats.pv;
                const Move predicted =
                    (pv.size() > 1U && pv.front() == chosen) ? pv[1] : kInvalidMove;
                strategy_->startPonder(board_, humanStone, predicted, ctx);
            }
            currentTurn = humanStone;
        } else {
            Move playerMove{};
            while (true) {
                std::string errMsg;
                const IoStatus st = io_.readPlayerMove(playerMove, errMsg);
                // Anchor deadline timer immediately upon receiving player input.
                turnStart = Clock::now();
                const PonderStats ponder = strategy_->stopPonder(
                    st == IoStatus::Ok ? playerMove : kInvalidMove);
                if (config.debug && ponder.predicted.isValid()) {
                    std::cerr << "[ponder] predicted=" << ponder.predicted.r << ','
                              << ponder.predicted.c << " hit=" << ponder.hit
                              << " depth=" << ponder.depth << " stop_us=" << ponder.stopUs << '\n';
                }

                if (st == IoStatus::Eof) {
                    return 0;
                }
                if (st == IoStatus::Invalid) {
                    io_.writeError(errMsg);
                    notifyInvalidInput(errMsg);
                    continue;
                }
                if (!Board::isInBounds(playerMove)) {
                    io_.writeError("move out of bounds");
                    notifyInvalidInput("move out of bounds");
                    continue;
                }
                if (!board_.isEmpty(playerMove)) {
                    io_.writeError("cell already occupied");
                    notifyInvalidInput("cell already occupied");
                    continue;
                }
                break;
            }

            const ForbiddenType forbidden =
                renjuChecker_.checkForbidden(board_, playerMove, humanStone);
            if (forbidden != ForbiddenType::None) {
                const std::string msg = makeForbiddenLossMessage(humanStone, forbidden);
                io_.writeGameOver(msg);
                notifyGameOver(msg);
                return 0;
            }

            board_.makeMove(playerMove, humanStone);
            notifyMovePlayed(playerMove, humanStone, nullptr);

            if (winChecker_.checkWin(board_, playerMove, humanStone)) {
                const std::string msg = makeWinMessage(humanStone);
                io_.writeGameOver(msg);
                notifyGameOver(msg);
                return 0;
            }
            if (board_.isFull()) {
                io_.writeGameOver("DRAW");
                notifyGameOver("DRAW");
                return 0;
            }

            currentTurn = botStone;
        }
    }
}

}  // namespace omok
