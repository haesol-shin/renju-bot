# AGENTS.md - renju-bot

This repository maintains the public 15x15 Renju (RIF standard) C++20 engine, desktop app, AI performance experiments, and game analysis tooling.

---

## 1. Core Requirements and Constraints

- **Rules and Protocol**: [`docs/spec/rules.md`](docs/spec/rules.md)
- **Architecture Design**: [`docs/design/architecture.md`](docs/design/architecture.md)
- **Experiment Log**: [`docs/experiments/README.md`](docs/experiments/README.md)

### Mandatory Constraints
1. **Game Rules**: `15 x 15` board, **standard RIF Renju rules** (Black forbidden moves: 3-3, 4-4, overline; White has no forbidden moves and wins with five or more in a row).
2. **Per-Move Time Limit**: **strict 2.0 s per turn** (default hard timeout <= 1,650 ms).
3. **No ML / Neural Networks / LLMs**: external LLM APIs, neural networks (NN/DL/NNUE), and machine learning (ML) models are strictly prohibited in the engine. Use 100% pure C++ search algorithms and hand-crafted domain heuristics only.
4. **Target Environment**: Windows, CPU-only (no GPU).
5. **Standard I/O Protocol**:
   - Keep `stdout` output strictly fixed at `COMP, r, c`.
   - Parse both `PLAYER, r, c` and `PLAYER: r, c` from `stdin`.
   - In move-protocol mode, send optional debug and board output only to `stderr`. The separate `--analyze` mode writes JSON Lines to `stdout` instead of move-protocol messages.
6. **Core Isolation**: `include/` and `src/` must compile standalone with standard C++20 and zero external libraries. Keep the launcher, web UI, arena, bridge, and external engine adapters strictly under `tools/`.
7. **Code Quality**: C++20 compliant with zero compiler warnings (`/W4` / `-Wall -Wextra`).

### Design Principles
- Separate board state, win detection, Renju forbidden-move checking, search/evaluation, I/O, and the game loop by single responsibility (SRP).
- Maintain Strategy (`IMoveStrategy`, `IEvaluator`/`ISearchEvaluator`), Factory (`StrategyFactory`), and Observer (`IGameObserver`) patterns for clean extensibility.

### Language Policy
- Documentation (`README.md`, `AGENTS.md`, `docs/**`), commit messages, and code comments must be written in English.
- Web UI copy (`tools/server/static/`) and post-game review labels (`tools/review.py`) remain in Korean.

---

## 2. Directory Layout

```text
renju-bot/
├── README.md
├── AGENTS.md
├── LICENSE
├── .gitleaks.toml
├── CMakeLists.txt
├── scripts/
│   ├── build.ps1
│   ├── sprt.ps1
│   └── release.ps1
├── docs/
│   ├── spec/
│   │   └── rules.md
│   ├── design/
│   │   └── architecture.md
│   └── experiments/
│       └── README.md
├── include/omok/
├── src/
├── tests/
│   └── puzzles/
└── tools/
    ├── arena.py
    ├── bridge.py
    ├── ladder.py
    ├── mine_losses.py
    ├── oracle_diff.py
    ├── pbrain.py
    ├── renju_referee.py
    ├── rapfi_report.py
    ├── review.py
    ├── engines/
    ├── launcher/
    ├── openings/
    └── server/
```

---

## 3. Build, Test, and SPRT

On Windows, use PowerShell 7, Visual Studio Build Tools with the C++ workload,
CMake, and Ninja. CTest runs tactical puzzles with a fixed node budget and one
thread. The production-clock puzzle check is separate and intended for Release.

```powershell
# Debug build + C++ unit tests
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Test

# Debug build + tests + interactive run
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Test -Run

# Release build + tests (for benchmarks / arena matches)
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Test

# Optional production-clock puzzle check (Release only)
.\build\release\test_puzzles.exe --production-clock

# Clean build
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Clean -Test

# Python tooling unit tests
python -m unittest discover -s tools -p "test_*.py"

# SPRT (STC: fixed nodes, LTC: real-time 1,650 ms limit)
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/sprt.ps1 -Base .\base.exe -Test .\test.exe -Preset stc
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/sprt.ps1 -Base .\base.exe -Test .\test.exe -Preset ltc
```

For distributed SPRT, open **Actions → Distributed SPRT → Run workflow**
or run `gh workflow run sprt.yml -f base_ref=main -f test_ref=my-branch`
(`-f mode=ltc` for the real clock; `-f base_args=...`/`-f test_args=...` per side).
Choose 1–20 shards and a positive even `games_per_shard` (defaults:
16 × 120). The total opening pairs must fit `tools/openings/balanced.txt`.
For a local shard, run `tools/arena.py` with `--preset stc --no-sprt`,
`--games N`, and `--opening-offset INDEX*N/2` (pass the computed integer).
Pass the shard JSONL files to `python tools/sprt_merge.py --out merged.json`
to report test (Bot A) versus base (Bot B).

Rapfi match and loss mining: **Actions → Rapfi match and loss mining** plays our engine against a downloaded
Rapfi and runs `tools/mine_losses.py` on the lost games. Rapfi is an opponent only (never committed, cached, or
uploaded; checksum pinned in the workflow). Mined games feed regression puzzles and diagnosis, never engine
parameters. Review mined puzzles before adding them to `tests/puzzles/`.

---

## 4. Workflow and Documentation Rules

1. **Design First, Implement Second**: update `docs/spec/rules.md` and `docs/design/architecture.md` before changing architecture or adding new strategies.
2. **Rule Verification First**: verify Renju edge cases (false 3-3, same-line 4-4, exact-five priority, White overline win) and protocol parsing with unit tests in `tests/`.
3. **Experiment Tracking**: whenever modifying search algorithms, heuristics, or time management, add a numbered report (`docs/experiments/001-*.md`) and update the summary table in `docs/experiments/README.md`.

---

## 5. Commit Convention

- Header: `type(scope): summary` (feat/fix/perf/refactor/test/docs/build/chore/exp)
- Body: `-` bullets, imperative, no fixed count. Required: why; the diff shows what.
- A rejected alternative only when another approach looks more natural (`- Rejected: X, because Y`).
- Each line 72 characters or fewer. No blank lines between bullets. No AI signature / co-authored-by trailer. English only. No em-dash.
- `git add <path>` only. Before pushing: `leakscan range <base>..HEAD --repo haesol-shin/renju-bot`.
