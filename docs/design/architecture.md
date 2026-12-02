# Architecture and Object-Oriented Design (ARCHITECTURE)

- **Version**: 0.2
- **Related Documents**: [`../spec/rules.md`](../spec/rules.md)

---

## 1. Class Diagram (UML)

```mermaid
classDiagram
    class Board {
        +static constexpr int kSize = 15
        +makeMove(Move, Stone) bool
        +unmakeMove() bool
        +at(int r, int c) Stone
        +isEmpty(Move) bool
        +isInBounds(Move) bool
        +moveCount() int
        +grid() const array~Stone, 225~&
        +zobristHash() uint64_t
        +hashForSide(Stone) uint64_t
    }

    class WinChecker {
        +checkWin(const Board&, Move lastMove, Stone) bool
        +isExactFive(const Board&, Move, Stone) bool
        +isFiveOrMore(const Board&, Move, Stone) bool
        +wouldWin(const Board&, Move, Stone) bool
    }

    class RenjuRuleChecker {
        -RuleConfig config_
        +checkForbidden(const Board&, Move, Stone) ForbiddenType
        +isForbidden(const Board&, Move, Stone) bool
    }

    class CandidateMoveGenerator {
        -const WinChecker& winChecker_
        -const RenjuRuleChecker& renjuChecker_
        +generate(const Board&, Stone) vector~Move~
        +generateForSearch(const Board&, Stone, array~ScoredMove, 225~&, int&, bool) TacticalStatus
        +heuristicMoveScore(const Board&, Move, Stone) int
    }

    class TranspositionTable {
        +newGeneration() void
        +probe(uint64_t, int, int, int, int, int&, Move&) bool
        +store(uint64_t, int, int, TTBound, Move, int) void
        +hitRate() double
    }

    class IEvaluator {
        <<interface>>
        +static constexpr int kWinScore = 1000000
        +evaluate(const Board&, Stone perspective) int
    }

    class ISearchEvaluator {
        <<interface>>
        +reset(const Board&) void
        +onMakeMove(const Board&, Move, Stone) void
        +onUnmakeMove(const Board&, Move, Stone) void
        +evaluateCurrent(Stone perspective) int
    }

    class PatternEvaluator
    class IncrementalPatternEvaluator

    class IMoveStrategy {
        <<interface>>
        +name() string_view
        +chooseMove(const Board&, Stone, const SearchContext&) SearchResult
    }

    class GreedyStrategy
    class AlphaBetaStrategy
    class IterativeDeepeningStrategy
    class VcfSearchStrategy

    class VcfSearcher {
        +newTurn() void
        +findWinningVcf(const Board&, Stone, const VcfLimits&) VcfResult
        +findWinningVcfInPlace(Board&, Stone, const VcfLimits&) VcfResult
        +analyzeOpponentVcf(const Board&, Stone, const VcfLimits&) OpponentVcfAnalysis
        +isForbiddenPointTrap(const Board&, Move, Stone) bool
    }

    class StrategyFactory {
        +create(string_view name, const EngineDeps&, const BotConfig&) unique_ptr~IMoveStrategy~
    }

    class IGameIO {
        <<interface>>
        +readFirstPlayer(int& outFirst) IoStatus
        +readPlayerMove(Move& outMove, string& errMsg) IoStatus
        +writeCompMove(Move) void
        +writeError(string_view msg) void
        +writeGameOver(string_view resultMsg) void
    }

    class StdGameIO

    class IGameObserver {
        <<interface>>
        +onGameStart(Stone botStone, Stone humanStone) void
        +onMovePlayed(const Board&, Move, Stone, const SearchStats*) void
        +onInvalidInput(string_view reason) void
        +onGameOver(const Board&, string_view resultMsg) void
    }

    class StderrMetricsObserver
    class ConsoleBoardObserver

    class GameEngine {
        -Board board_
        -RuleConfig ruleConfig_
        -const WinChecker& winChecker_
        -const RenjuRuleChecker& renjuChecker_
        -IGameIO& io_
        -unique_ptr~IMoveStrategy~ strategy_
        -vector~unique_ptr~IGameObserver~~ observers_
        +addObserver(unique_ptr~IGameObserver~) void
        +run(const BotConfig&) int
    }

    IEvaluator <|-- ISearchEvaluator
    IEvaluator <|.. PatternEvaluator
    ISearchEvaluator <|.. IncrementalPatternEvaluator

    IMoveStrategy <|.. GreedyStrategy
    IMoveStrategy <|.. AlphaBetaStrategy
    IMoveStrategy <|.. IterativeDeepeningStrategy
    IMoveStrategy <|.. VcfSearchStrategy

    IGameIO <|.. StdGameIO
    IGameObserver <|.. StderrMetricsObserver
    IGameObserver <|.. ConsoleBoardObserver

    GameEngine --> Board
    GameEngine --> WinChecker
    GameEngine --> RenjuRuleChecker
    GameEngine --> IGameIO
    GameEngine --> IMoveStrategy
    GameEngine --> IGameObserver
    StrategyFactory ..> IMoveStrategy : creates
    GreedyStrategy --> IEvaluator
    GreedyStrategy --> CandidateMoveGenerator
    AlphaBetaStrategy --> IEvaluator
    AlphaBetaStrategy --> CandidateMoveGenerator
    IterativeDeepeningStrategy --> ISearchEvaluator
    IterativeDeepeningStrategy --> CandidateMoveGenerator
    IterativeDeepeningStrategy --> TranspositionTable
    VcfSearchStrategy --> ISearchEvaluator
    VcfSearchStrategy --> CandidateMoveGenerator
    VcfSearchStrategy --> TranspositionTable
    VcfSearchStrategy --> VcfSearcher
    CandidateMoveGenerator --> WinChecker
    CandidateMoveGenerator --> RenjuRuleChecker
    VcfSearcher --> WinChecker
    VcfSearcher --> RenjuRuleChecker
```

---

## 2. Directory and File Layout (`include/omok/`, `src/`)

A simple, consistent layout is maintained so the core compiles cleanly with either CMake or a single compiler command (`cl /std:c++20 /W4 /Iinclude src/*.cpp ...`).

```text
include/omok/
├── types.hpp                     # Stone, Move, RuleConfig, BotConfig, ForbiddenType, SearchStats, SearchResult
├── board.hpp                     # Board (15x15 + Zobrist hash)
├── win_checker.hpp               # WinChecker
├── renju_rule_checker.hpp        # RenjuRuleChecker (RIF standard, recursive false 3-3)
├── evaluator.hpp                 # IEvaluator, ISearchEvaluator, TacticalSummary (EXP-009 O(1) tactical summary)
├── opening_book.hpp              # OpeningBook (EXP-009 D4 8-symmetry canonical opening book, SRP)
├── cli_options.hpp               # parseBotArgs / applyLevelPreset (--level 1..5, --no-book; split from main.cpp for unit testing)
├── pattern_evaluator.hpp         # PatternEvaluator (v1/v2 static evaluation)
├── incremental_evaluator.hpp     # IncrementalPatternEvaluator (v3/v4 4-line incremental evaluation)
├── transposition_table.hpp       # TranspositionTable (32MB pre-touch, generation, ply adjustment)
├── move_generator.hpp            # CandidateMoveGenerator (multi-stage fallback, forbidden filtering, threat ordering)
├── move_strategy.hpp             # IMoveStrategy, SearchContext
├── greedy_strategy.hpp           # v1: GreedyStrategy
├── alphabeta_strategy.hpp        # v2: AlphaBetaStrategy
├── id_tt_strategy.hpp            # v3: IterativeDeepeningStrategy
├── vcf_search.hpp                # Dedicated VCF attack/defense searcher (v4 internal module)
├── vcf_strategy.hpp              # v4: VcfSearchStrategy
├── strategy_factory.hpp          # StrategyFactory (Factory Pattern)
├── game_io.hpp                   # IGameIO, StdGameIO (exception-free from_chars parsing)
├── game_observer.hpp             # IGameObserver, StderrMetricsObserver, ConsoleBoardObserver
└── game_engine.hpp               # GameEngine (decoupled from concrete strategies)
```

---

## 3. Design Pattern Rationale

1. **Strategy Pattern (`IMoveStrategy`, `IEvaluator` / `ISearchEvaluator`)**
   - `GameEngine` depends solely on the `IMoveStrategy` interface (DIP).
   - Switching strategies (`v1(greedy)` -> `v2(alphabeta)` -> `v3(id_tt)` -> `v4(vcf)`) or adding new algorithms requires no changes to `GameEngine` (OCP).
   - Separating static evaluation (`IEvaluator`) and incremental evaluation (`ISearchEvaluator`) into an interface hierarchy satisfies both the simplicity of v1/v2 and the performance of v3/v4.
2. **Factory Pattern (`StrategyFactory`)**
   - Centralizes strategy and evaluator assembly based on CLI options (`--strategy`), reducing coupling in `main.cpp` and `GameEngine`.
3. **Observer Pattern (`IGameObserver`)**
   - Decouples `--debug` (JSON telemetry) and `--show-board` (console visualization) from the core game loop in `GameEngine`.
   - In standard protocol mode, no observers are registered, structurally eliminating any risk of `stdout`/`stderr` protocol pollution.

---

## 4. Core Invariants

- **DIP Invariant**: `game_engine.hpp` and `game_engine.cpp` never `#include` any concrete strategy header (`greedy_strategy.hpp`, etc.).
- **Board Restoration Invariant**: Every search strategy copies `const Board&` locally for search, and every `makeMove` is paired with a symmetric `unmakeMove`.
- **Single Time-Anchor Invariant**: Immediately after `GameEngine` finishes parsing the opponent's input, it records `turnStart = steady_clock::now()` and passes it via `SearchContext.deadline`.
- **Zero-Foul Invariant**: Black forbidden moves are blocked in the candidate generator, during TT move validation, and immediately before returning the final move.

## 5. Tooling Layer Extensions (`tools/`, outside core engine)

- `ExperimentRegistry` (`tools/server/experiments.py`): Thread-safe store that validates and accumulates experiment events. HTTP handlers depend only on the registry (SRP).
- `ExperimentPublisher` (`tools/arena.py`): Event callback implementation invoked by `play_game`. Dispatches via a background queue (Observer style: the arena does not depend on delivery success).
- `bridge.py --ui`: Local form -> `RemoteBridge` setup (separates UI from bridge logic).

## 6. Engine Extension Architecture (M1-M4)

The existing class structure (Section 1 UML) is preserved; the extensions below are confined to the internals of `VcfSearchStrategy` and the `VcfSearcher` layer (`GameEngine` and `IMoveStrategy` signatures remain unchanged, OCP).

| Milestone | Structural Changes | Target |
| --- | --- | --- |
| M1 | Leaf VCF (both colors), VCF/VCT omission fixes, root safety check and final-move post-verification | `vcf_search`, `vcf_strategy` |
| M2 | Per-cell `pattern4` shared across move generation, evaluation, and VCF; df-pn VCT searcher | `move_generator`, `pattern_evaluator`, `incremental_evaluator`, `vcf_search` |
| M3 | Lazy SMP (per-thread `Board` copy and search state, shared `TranspositionTable`), pondering | `vcf_strategy`, `transposition_table` |
| M4 | Opening book expansion, evaluation improvements | `opening_book`, evaluators |

- **Threading Model**: Each search thread owns a local `Board` copy and its own Killer/History tables, sharing only the `TranspositionTable` (preserving the Section 4 board restoration invariant). `--threads 1` takes the exact single-threaded path as a single-threaded compatibility mode. To avoid data races, TT entries are read lock-free with key verification, and stop signals propagate via an atomic flag.
- **Time Invariant Preserved**: Regardless of thread count, a single Deadline (1,650ms) is shared and every thread exits after periodic checks.
- **Verification Pipeline**: Puzzle runner (`tests/`) -> STC (fixed-node) SPRT -> LTC SPRT; external engine matches connect to `tools/arena.py` via `tools/gomocup_adapter*` (pbrain).
- **Rejected**: NMP (EXP-010), Texel/SPSA (could be interpreted as ML), MCTS.

## 7. Distribution Architecture (`tools/`, outside core engine)

```text
Engine exe (static CRT, /MT /GL /LTCG)  <-  Launcher exe (Nuitka)
                                             |- Local server (tools/server) + auto browser launch
                                             |- Built-in bridge (join by room code)
                                             `- Quick Tunnel (cloudflared, downloaded on first use) -> Online room
```

- The launcher lives in `tools/launcher/`, and user configuration is stored in `%APPDATA%`. A relay server is deferred.
- Online rooms enforce access tokens, rate limiting, and room expiration.
- Rejected: UPX (false-positive AV risk on executables), ngrok (external account dependency), port-forwarding as default path, P2P.
- The principle of keeping networking code out of the core (`include/`, `src/`) is strictly maintained.
