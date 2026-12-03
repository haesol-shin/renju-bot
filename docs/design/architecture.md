# Architecture and Object-Oriented Design (ARCHITECTURE)

- **Related Document**: [`../spec/rules.md`](../spec/rules.md)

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

The core layout stays flat and self-contained so it compiles cleanly via CMake or a single compiler invocation (`cl /std:c++20 /W4 /Iinclude src/*.cpp ...`).

```text
include/omok/
├── types.hpp                     # Stone, Move, RuleConfig, BotConfig, ForbiddenType, SearchStats, SearchResult
├── board.hpp                     # Board (15x15 + Zobrist hash)
├── win_checker.hpp               # WinChecker
├── renju_rule_checker.hpp        # RenjuRuleChecker (RIF standard, recursive false 3-3)
├── evaluator.hpp                 # IEvaluator, ISearchEvaluator, TacticalSummary (EXP-009 O(1) tactical summary)
├── opening_book.hpp              # OpeningBook (EXP-009 D4 8-symmetry normalized book, SRP)
├── cli_options.hpp               # parseBotArgs / applyLevelPreset (--level 1..5, --no-book; split from main.cpp for unit tests)
├── pattern_evaluator.hpp         # PatternEvaluator (v1/v2 static evaluation)
├── incremental_evaluator.hpp     # IncrementalPatternEvaluator (v3/v4 4-line incremental evaluation)
├── transposition_table.hpp       # TranspositionTable (32MB pre-touch, generation, ply adjustment)
├── move_generator.hpp            # CandidateMoveGenerator (multi-tier fallback, forbidden filtering, threat ordering)
├── move_strategy.hpp             # IMoveStrategy, SearchContext
├── greedy_strategy.hpp           # v1: GreedyStrategy
├── alphabeta_strategy.hpp        # v2: AlphaBetaStrategy
├── id_tt_strategy.hpp            # v3: IterativeDeepeningStrategy
├── vcf_search.hpp                # Attack/defense VCF solver (v4 internal module)
├── vcf_strategy.hpp              # v4: VcfSearchStrategy
├── strategy_factory.hpp          # StrategyFactory (Factory Pattern)
├── game_io.hpp                   # IGameIO, StdGameIO (exception-free from_chars parsing)
├── game_observer.hpp             # IGameObserver, StderrMetricsObserver, ConsoleBoardObserver
└── game_engine.hpp               # GameEngine (decoupled from concrete strategies)
```

---

## 3. Design Pattern Rationale

1. **Strategy Pattern (`IMoveStrategy`, `IEvaluator` / `ISearchEvaluator`)**
   - `GameEngine` depends only on the `IMoveStrategy` interface (DIP).
   - Switching between `v1(greedy)` -> `v2(alphabeta)` -> `v3(id_tt)` -> `v4(vcf)` or adding new search algorithms requires no changes to `GameEngine` (OCP).
   - Splitting static evaluation (`IEvaluator`) and incremental evaluation (`ISearchEvaluator`) keeps v1/v2 simple while giving v3/v4 incremental speed.
2. **Factory Pattern (`StrategyFactory`)**
   - Centralizes strategy and evaluator construction from CLI options (`--strategy`), decoupling `main.cpp` and `GameEngine`.
3. **Observer Pattern (`IGameObserver`)**
   - Separates `--debug` (JSON telemetry) and `--show-board` (console visualization) from the core game loop.
   - In default mode, no observers are registered, structurally eliminating `stdout`/`stderr` protocol contamination.

---

## 4. Core Invariants

- **DIP Invariant**: `game_engine.hpp` and `game_engine.cpp` never `#include` any concrete strategy header (such as `greedy_strategy.hpp`).
- **Board Restoration Invariant**: every strategy searches on a local copy of `const Board&`, and every `makeMove` is paired with a matching `unmakeMove`.
- **Single Time Anchor Invariant**: `GameEngine` records `turnStart = steady_clock::now()` immediately after parsing the opponent's move and passes it via `SearchContext.deadline`.
- **Zero-Foul Invariant**: Black forbidden moves are filtered at move generation, TT move validation, and final move return.

## 5. Tooling Layer (`tools/`, Separated from Core Engine)

- `ExperimentRegistry` (`tools/server/experiments.py`): thread-safe store that validates and aggregates experiment events; HTTP handlers depend only on the registry (SRP).
- `ExperimentPublisher` (`tools/arena.py`): event callback invoked by `play_game`, dispatching via a background queue (Observer-style; the arena never fails if publishing fails).
- `bridge.py --ui`: local form -> `RemoteBridge` configuration (separates UI from bridge transport logic).

## 6. Engine Extension Structure (M1-M4)

The core class hierarchy (Section 1 UML) stays intact; the extensions below remain encapsulated inside `VcfSearchStrategy` and `VcfSearcher` (`GameEngine` and `IMoveStrategy` signatures remain unchanged, OCP).

| Milestone | Structural Change | Scope |
| --- | --- | --- |
| M1 | Leaf VCF (both colors), VCF/VCT bug fixes, root safety check and post-search verification | `vcf_search`, `vcf_strategy` |
| M2 | Per-cell `pattern4` shared by move generation, evaluation, and VCF; df-pn VCT solver | `move_generator`, `pattern_evaluator`, `incremental_evaluator`, `vcf_search` |
| M3 | Lazy SMP (per-thread `Board` copy and search state, shared `TranspositionTable`), pondering | `vcf_strategy`, `transposition_table` |
| M4 | Opening book expansion, evaluation improvements | `opening_book`, evaluators |

- **Threading Model**: each search thread owns a local `Board` copy and its own Killer/History tables, sharing only `TranspositionTable` (preserving the Section 4 board restoration invariant). `--threads 1` uses the exact single-threaded path as a single-threaded compatibility mode. TT entries use lock-free key verification to avoid data races, and stop signals propagate via atomic flags.
- **Time Invariant**: regardless of thread count, all threads share a single Deadline (1,650 ms) and exit on periodic checks.
- **Verification Pipeline**: puzzle runner (`tests/`) -> STC (fixed-node) SPRT -> LTC SPRT; external Gomocup engines connect to `tools/arena.py` via `tools/pbrain.py`.
- **Rejected**: NMP (EXP-010), Texel/SPSA (potential ML ambiguity), MCTS.

## 7. Distribution Architecture (`tools/`, Separated from Core Engine)

```text
Engine exe (static CRT, /MT /GL /LTCG)  <-  Launcher exe (Nuitka)
                                             |- Local server (tools/server) + app window (pywebview/WebView2, browser fallback)
                                             |- Built-in bridge (join via room code)
                                             `- Quick Tunnel (cloudflared, downloaded on first use) -> online rooms
```

- The launcher lives in `tools/launcher/` and stores user settings in `%APPDATA%`. It serves on a stable port so the page origin (and its localStorage) is the same on every run; the WebView2 profile is kept in `%APPDATA%/Omok/webview`.
- Post-game review runs `omok_bot --analyze --nodes N --threads 1`. Each
  analyzed ply starts with fresh search and tactical state. Before/after
  searches and tactical proofs retain their separate node allowances and
  order. A game prefix can therefore be analyzed independently and reused
  for the same engine build and review options.
- Foreground review and opt-in local human-vs-bot pre-analysis share at
  most `max(1, min(cores - 1, 6))` below-normal-priority worker processes.
  Workers can finish out of order, but polling exposes only the contiguous
  ply-ordered prefix. A terminal timeout marker is not a move; the game
  result still carries its timeout reason. Enable pre-analysis with the
  server's `--pre-analyze` flag; it is off by default.
- Online rooms enforce access tokens, rate limiting, and room expiration.
  A dedicated relay server is deferred.
- Rejected: UPX (antivirus false-positive risk), ngrok (external account dependency), default port forwarding, P2P.
- The core engine (`include/`, `src/`) contains zero networking code.
