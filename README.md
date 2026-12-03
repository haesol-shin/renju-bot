# renju-bot

Renju (15x15, RIF rules) engine and desktop app. Pure search, no machine learning.

<!-- Screenshots: place captures in docs/images/ (e.g., docs/images/desktop-ui.png, docs/images/game-review.png) -->

## Features

### Engine (C++20, standard library only)
- **RIF Renju rules**: exact-five priority for Black, overline, double-four (including same-line double-four), and recursive false double-three detection; five-or-more win for White with no forbidden moves.
- **Parallel search**: iterative-deepening alpha-beta (PVS, aspiration windows, killer/history heuristics, LMR, safe RFP) with Lazy SMP and a lock-free transposition table.
- **Pondering**: background search during the opponent's turn with strict per-turn deadline enforcement (1,650 ms hard cutoff under a 2.0 s turn limit).
- **Tactical solvers**: attack/defense VCF, multi-step VCT, and open-three reply restriction. Root safety verification and the df-pn solver are opt-in in code; real-clock SPRT showed no gain (see [EXP-012](docs/experiments/010-actions-ltc-sprt.md)).
- **Evaluation and openings**: incremental 4-direction threat-pattern evaluator (bitline LUTs, no neural networks or ML) and a D4-symmetry opening book.

### Desktop App & Web UI
- **Single-file Windows app**: `Omok.exe` bundles the engine, local web server, and browser launcher.
- **Rated opponents**: 5 difficulty presets (`--level 1..5`), continuous rating slider (`--strength 0..100`), and an adaptive rating mode.
- **Game review**: Chess.com-style post-game analysis with move classifications, win-probability graph, and principal variation playback.
- **Online play & custom bots**: shareable online rooms via Cloudflare Quick Tunnel, plus upload/launch support for your own external bot executable.

### Tooling (`tools/`)
- **Arena & SPRT**: parallel match runner (`tools/arena.py`) with pentanomial Elo, LOS, and SPRT (`scripts/sprt.ps1`).
- **Gomocup bridge**: pbrain protocol adapter (`tools/pbrain.py`) for testing against external Gomocup engines.
- **Loss mining**: `tools/mine_losses.py` finds the move that lost each game and writes verified regression puzzles.
- **Rating ladder**: automated calibration suite (`tools/ladder.py`) for mapping `--strength` to Elo ratings.

## Quick Start

### Users (Windows)
Download `Omok.exe` from the [latest release](https://github.com/haesol-shin/renju-bot/releases/latest) and double-click it; the game opens in your browser. If SmartScreen warns on first run, choose More info, then Run anyway. Some school or company networks block the temporary Cloudflare links used by online rooms.

### Developers
On Windows, install PowerShell 7 (`pwsh`), Visual Studio 2022 or Build Tools with the Desktop development with C++ workload (MSVC and Windows SDK), CMake, and Ninja. Install Python 3.12+ to run the tooling or web UI.

```powershell
# Release build + C++ unit tests
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Test

# Debug build + tests + interactive run
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Test -Run
```

The standalone engine is built at `build/release/omok_bot.exe` (or `build/debug/omok_bot.exe`). To build the desktop bundle, run `pwsh -NoProfile -ExecutionPolicy Bypass -File tools/launcher/build.ps1` after building the Release engine. The bundle opens the web UI by default; view its MIT notice in the UI footer or by running `.\build\launcher\dist\Omok.exe --license` from a terminal.

## Engine Protocol

The engine communicates over `stdin` / `stdout` with zero extra output unless requested:

1. Send `0` (engine plays first as Black) or `1` (player plays first as Black).
2. Exchange moves using `PLAYER, r, c` (also accepts `PLAYER: r, c`) and `COMP, r, c`, with 0-indexed coordinates `0 <= r, c < 15`.
3. Optional telemetry (`--debug`) and board display (`--show-board`) go to `stderr`. The separate `--analyze` mode reads a JSON game request from `stdin` and writes JSON Lines to `stdout` instead of running the move protocol.

See [docs/spec/rules.md](docs/spec/rules.md) for full rule and protocol details.

### Key CLI Flags

| Flag | Description |
| --- | --- |
| `--threads <1..64>` | Lazy SMP search threads (default: half of hardware concurrency, rounded down, at least one; `1` for single-threaded mode) |
| `--no-ponder` | Disable background pondering during the opponent's turn |
| `--strength <0..100>` | Continuous playing strength (`100` = full strength; `<100` scales nodes, top-K softmax, and realism) |
| `--level <1..5>` | Five preset difficulty levels mapped onto `--strength` |
| `--analyze` | Run position analysis mode (`--analyze-ms <1..30000>`, `--multipv <1..225>`, `--analyze-from <ply>` and `--analyze-side <B\|W\|both>` to analyze only part of the game) |
| `--nodes <0..1000000000>` | Node budget per move; approximate under SMP, with separate tactical-stage limits (`0` = time control only) |
| `--time-ms <50..30000>` | Hard per-move time limit in milliseconds (default: `1650`, soft: `900`) |

Additional options include `--soft-time-ms`, `--tt-mb`, `--strategy`, `--no-book`, `--seed`, `--opening`, `--debug`, and `--show-board` (see [src/cli_options.cpp](src/cli_options.cpp)).

## Strength

Engine progression from greedy baseline through iterative deepening, bitline LUTs, VCF/VCT, and pruning is tracked quantitatively in [docs/experiments/README.md](docs/experiments/README.md).

- **Self-play progression**: verified across balanced and RIF-26 opening suites with zero timeouts and zero forbidden-move fouls.
- **External benchmark (Rapfi)**: run on demand, see [Measuring against Rapfi](#measuring-against-rapfi).

## Architecture

The C++20 core (`include/omok/`, `src/`) has zero external dependencies and separates board state, RIF rule checking, evaluation, search, and I/O behind clean interfaces (`IMoveStrategy`, `IEvaluator` / `ISearchEvaluator`, `StrategyFactory`, `IGameObserver`, `IGameIO`). The Python tooling, web UI, and desktop launcher live strictly under `tools/`.

See [docs/design/architecture.md](docs/design/architecture.md) for the class diagram, invariants, and threading model.

## Testing & SPRT

```powershell
# C++ unit tests plus fixed-node, single-threaded tactical puzzles
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Test

# Optional production-clock puzzle check (Release only)
.\build\release\test_puzzles.exe --production-clock

# Python referee, arena, review, and server tests
python -m unittest discover -s tools -p "test_*.py"

# SPRT (STC: fixed nodes; LTC: real-time 1650 ms clock)
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/sprt.ps1 -Base base.exe -Test test.exe -Preset stc
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/sprt.ps1 -Base base.exe -Test test.exe -Preset ltc
```

Windows [CI](.github/workflows/ci.yml) runs the Release C++ tests and Python tooling tests on pushes and pull requests to `main`.

With `--remote-only`, creating a room returns an `owner_token` once. Send it in the JSON body of start and stop requests. The web UI keeps it in the creating browser tab; room links and bot invitations do not contain it.

Run [distributed SPRT](.github/workflows/sprt.yml) from the Actions tab,
or compare two branches, tags, or commit SHAs with:

```sh
gh workflow run sprt.yml -f base_ref=main -f test_ref=my-branch
gh workflow run sprt.yml -f base_ref=main -f test_ref=main -f mode=ltc -f base_args=--no-ponder -f games_per_shard=60 -f shards=20
```

By default (`mode=stc`), 16 runners each play 120 games at 200,000 nodes per move.
`mode=ltc` plays on the real 1,650 ms clock with 2 search threads and pondering,
two games per runner. `base_args` and `test_args` add flags to one side only.
Shards use disjoint balanced openings and finish every scheduled game.
The workflow summary reports test-vs-base Elo, its 95% confidence interval,
and the SPRT verdict. Download `sprt-merged` for the summary JSON or the
individual `sprt-shard-*` artifacts for the game logs.

## Measuring against Rapfi

[Rapfi](https://github.com/dotb1ue/rapfi) is a much stronger external engine, so it exposes weaknesses that
self-play shares on both sides. It is only an opponent: nothing of it enters `include/` or `src/`.
Run the [Rapfi match](.github/workflows/rapfi.yml) from the Actions tab:

```sh
gh workflow run rapfi.yml -f ref=main -f rapfi_ms=100,300,1000 -f shards=6 -f games_per_shard=40
```

Each Rapfi level (milliseconds per move) plays `shards` x `games_per_shard` games against our engine on its real
1,650 ms clock (`our_args` defaults to `--threads 2`). Games run one at a time per runner so both engines get
their CPUs. The summary reports W-L-D, score, Elo with a 95% confidence interval, and any timeout, crash,
invalid move, or forbidden move per level. This is a measurement, not an SPRT verdict. Rapfi (GPL-3.0, release
250615) is downloaded at run time and checked against a pinned SHA-256; it is never committed or uploaded.

## Mining losses

Win rate alone says nothing about why a game was lost. `tools/mine_losses.py` replays each lost game through
`omok_bot --analyze` and finds the decisive move:

```sh
python tools/mine_losses.py arena-games.jsonl --side Ours --bot build/release/omok_bot.exe --out loss-mining
```

- The first of our plies that allows a proven VCF/VCT (`allowed_vcf`, `allowed_vct`) or misses a proven win
  (`missed_win`) is the candidate. If that position was already lost, the previous ply is used
  (`lost_before_horizon`). Games without a proof are only counted (`eval_drift`).
- A candidate becomes a puzzle only after two deeper (`--verify-ms`, one thread) re-analyses agree that the
  move loses and a safe alternative exists. A step-back candidate (`lost_before_horizon`) has no proof of
  its own: it needs a surviving alternative, and the later loser ply (after the actual replies) must still be
  lost at `--verify-ms`. A position is marked as seen only after a game at it verified, so a failed
  verification does not hide later games. Puzzles are deduplicated by board symmetry and against
  `tests/puzzles/`. `--max-games` takes lost games round-robin across the input files. The `good` list of a
  `win` puzzle holds only the winning first moves the deep search listed, so it may be incomplete (the
  summary says so); review it before adding the puzzle.
- Output: `puzzles/` (tests/puzzles format; `expect` is measured with `test_puzzles`), `summary.md` (counts per
  class and game phase), and `candidates.jsonl`.
- Timeouts, invalid moves, crashes, and forbidden moves by our side (`--side`) are bug signals: those games
  are excluded, listed at the top of the summary, and make the command exit non-zero. The same faults by the
  opponent are listed as informational only.

The Rapfi workflow runs this per level and uploads `loss-mining-<ms>` artifacts. Puzzles are added to
`tests/puzzles/` only after a manual review. Mined games are for regression puzzles and diagnosis, never for
fitting engine parameters.

### Diagnosing a disagreement

`--analyze` rows also describe how the root search treated the played move, its raw choice (`raw_best`,
before any proof or safe-alternative substitution), and cells listed in an optional request field,
`{"moves":[...],"probe":[[r,c],...]}`. `multipv` reports how many moves were requested, returned and
actually scored (`scored` = scored at the final depth, `scored_any` = scored at some depth); the search keeps
at most 5 ranked moves, so `returned` can be below `--multipv`. Each entry of `moves` has a `status`
(`not_generated`, `cut_cap` for the 28-move root cap, `filtered`, `unsearched`, `shallow`, `full`,
`shortcut`, `occupied`), `rank`, `score`, `depth`, and `features`: own threats created and opponent threats
removed per direction (five, flex4, block4, flex3, block3, flex2), 4-3 / 3-3 / 4-4 flags, Black forbidden type,
and distance to the last two stones. A `full` score at a fail-low is an upper bound.

`tools/oracle_diff.py` asks a local Rapfi for its move (`--rapfi-ms`, one thread) at mined positions, probes it
through `--analyze`, and writes `diag.md` and `diag.jsonl` with each disagreement classed as not generated or
cut (a), searched shallow (b), searched fully but ranked low (c), or the same move (d). Run it with an output
directory outside the repository. It states hypotheses about features only; it never produces engine weights.

## License

MIT License. See [LICENSE](LICENSE) for details.
