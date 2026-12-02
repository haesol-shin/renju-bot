# renju-bot

Renju (15x15, RIF rules) engine and desktop app. Pure search, no machine learning.

<!-- Screenshots: place captures in docs/images/ (e.g., docs/images/desktop-ui.png, docs/images/game-review.png) -->

## Features

### Engine (C++20, standard library only)
- **RIF Renju rules**: exact-five priority for Black, overline, double-four (including same-line double-four), and recursive false double-three detection; five-or-more win for White with no forbidden moves.
- **Parallel search**: iterative-deepening alpha-beta (PVS, aspiration windows, killer/history heuristics, LMR, safe RFP) with Lazy SMP and a lock-free transposition table.
- **Pondering**: background search during the opponent's turn with strict per-turn deadline enforcement (1,650 ms hard cutoff under a 2.0 s turn limit).
- **Tactical solvers**: attack/defense VCF, multi-step VCT with df-pn, open-three reply restriction, and root safety verification.
- **Evaluation and openings**: incremental 4-direction threat-pattern evaluator (bitline LUTs, no neural networks or ML) and a D4-symmetry opening book.

### Desktop App & Web UI
- **Single-file Windows app**: `Omok.exe` bundles the engine, local web server, and browser launcher.
- **Rated opponents**: 5 difficulty presets (`--level 1..5`), continuous rating slider (`--strength 0..100`), and an adaptive rating mode.
- **Game review**: Chess.com-style post-game analysis with move classifications, win-probability graph, and principal variation playback.
- **Online play & custom bots**: shareable online rooms via Cloudflare Quick Tunnel, plus upload/launch support for your own external bot executable.

### Tooling (`tools/`)
- **Arena & SPRT**: parallel match runner (`tools/arena.py`) with pentanomial Elo, LOS, and SPRT (`scripts/sprt.ps1`).
- **Gomocup bridge**: pbrain protocol adapter (`tools/pbrain.py`) for testing against external Gomocup engines.
- **Rating ladder**: automated calibration suite (`tools/ladder.py`) for mapping `--strength` to Elo ratings.

## Quick Start

### Users (Windows)
Download the latest `Omok.exe` from [GitHub Releases](https://github.com/haesol-shin/renju-bot/releases) and run it. The launcher starts a local server and opens the board UI in your browser automatically.

### Developers
Requires Windows, CMake, a C++20 compiler (MSVC or MinGW), and Python 3.12+ for tools.

```powershell
# Release build + C++ unit tests
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Test

# Debug build + tests + interactive run
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Test -Run
```

The standalone engine binary is built under `build/Release/omok_bot.exe` (or `build/Debug/omok_bot.exe`).

## Engine Protocol

The engine communicates over `stdin` / `stdout` with zero extra output unless requested:

1. Send `0` (engine plays first as Black) or `1` (player plays first as Black).
2. Exchange moves using `PLAYER, r, c` (also accepts `PLAYER: r, c`) and `COMP, r, c`, with 0-indexed coordinates `0 <= r, c < 15`.
3. Optional telemetry (`--debug`) and analysis output are written to `stderr` only.

See [docs/spec/rules.md](docs/spec/rules.md) for full rule and protocol details.

### Key CLI Flags

| Flag | Description |
| --- | --- |
| `--threads <1..64>` | Lazy SMP search threads (default: physical core count; `1` for single-threaded mode) |
| `--no-ponder` | Disable background pondering during the opponent's turn |
| `--strength <0..100>` | Continuous playing strength (`100` = full strength; `<100` scales nodes, top-K softmax, and realism) |
| `--level <1..5>` | Five preset difficulty levels mapped onto `--strength` |
| `--analyze` | Run position analysis mode (`--analyze-ms <1..30000>`, `--multipv <1..225>`) |
| `--nodes <0..1000000000>` | Hard node budget per move (`0` = unlimited, time-controlled) |
| `--time-ms <50..30000>` | Hard per-move time limit in milliseconds (default: `1650`, soft: `900`) |

Additional options include `--soft-time-ms`, `--tt-mb`, `--strategy`, `--no-book`, `--seed`, `--opening`, `--debug`, and `--show-board` (see [src/cli_options.cpp](src/cli_options.cpp)).

## Strength

Engine progression from greedy baseline through iterative deepening, bitline LUTs, VCF/VCT, and pruning is tracked quantitatively in [docs/experiments/README.md](docs/experiments/README.md).

- **Self-play progression**: verified across balanced and RIF-26 opening suites with zero timeouts and zero forbidden-move fouls.
- **External benchmark (Rapfi)**: TBD.

## Architecture

The C++20 core (`include/omok/`, `src/`) has zero external dependencies and separates board state, RIF rule checking, evaluation, search, and I/O behind clean interfaces (`IMoveStrategy`, `IEvaluator` / `ISearchEvaluator`, `StrategyFactory`, `IGameObserver`, `IGameIO`). The Python tooling, web UI, and desktop launcher live strictly under `tools/`.

See [docs/design/architecture.md](docs/design/architecture.md) for the class diagram, invariants, and threading model.

## Testing & SPRT

```powershell
# C++ unit & tactical puzzle tests
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Test

# Python referee, arena, review, and server tests
python -m unittest discover -s tools -p "test_*.py"

# SPRT (STC: fixed nodes; LTC: real-time 1650 ms clock)
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/sprt.ps1 -Base base.exe -Test test.exe -Preset stc
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/sprt.ps1 -Base base.exe -Test test.exe -Preset ltc
```

Windows [CI](.github/workflows/ci.yml) runs the Release C++ tests and Python tooling tests on pushes and pull requests to `main`.

Run [distributed STC SPRT](.github/workflows/sprt.yml) from the Actions tab,
or compare two branches, tags, or commit SHAs with:

```sh
gh workflow run sprt.yml -f base_ref=main -f test_ref=my-branch
```

By default, 16 runners each play 120 games at 200,000 nodes per move.
Shards use disjoint balanced openings and finish every scheduled game.
The workflow summary reports test-vs-base Elo, its 95% confidence interval,
and the SPRT verdict. Download `sprt-merged` for the summary JSON or the
individual `sprt-shard-*` artifacts for the game logs.

## License

MIT License. See [LICENSE](LICENSE) for details.
