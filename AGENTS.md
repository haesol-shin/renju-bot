# AGENTS.md - renju-bot

This repository maintains the reference design and implementation of a C++20 Renju (Gomoku) engine, AI performance experiments, and match analysis tools.

---

## 1. Core Requirements and Constraints

- **Rules and Protocol**: [`docs/spec/rules.md`](docs/spec/rules.md)

### Mandatory Constraints
1. **Game Rules**: `15 x 15` board, **standard RIF Renju rules** (forbidden moves for Black: 3-3, 4-4, overline; no forbidden moves for White, 5-or-more in a row wins)
2. **Per-Turn Time Limit**: **strict 2.0-second limit per turn** (hard timeout safety margin required, e.g., return within 1.65s)
3. **No ML / Neural Networks / LLMs**: External LLM APIs as well as **implementing or using neural networks (NN/DL/NNUE) or machine learning (ML) models are strictly prohibited**. Only 100% pure C++ search algorithms and domain heuristics are used.
4. **Execution Environment**: Windows, CPU-only (no GPU). Reference machine: Intel i9-11900K, 64GB RAM.
5. **Standard I/O Protocol**:
   - Output conforms to `COMP, r, c` (or `COM: r, c`; this project standardizes on `COMP, r, c`)
   - Input flexibly parses both `PLAYER, r, c` and `PLAYER: r, c`
   - Debug/analysis metadata is written only to `stderr` (when enabled via CLI flag) so it never pollutes the protocol parser
6. **Object-Oriented Design**:
   - SOLID principles (SRP: separate board, win detection, Renju rule checking, search/AI, I/O, and game engine)
   - Apply at least one design pattern (Strategy, Factory, Observer, etc.)
7. **Core Isolation**: `include/` and `src/` must compile standalone with standard C++20 and zero external libraries. Match simulators, web UI, and remote bridges are completely separated under `tools/`.

---

## 2. Directory Structure

```text
renju-bot/
├── README.md
├── AGENTS.md
├── CMakeLists.txt
├── scripts/build.ps1
├── docs/
│   ├── spec/
│   │   └── rules.md
│   ├── design/
│   │   └── architecture.md
│   └── experiments/
│       └── README.md
├── include/
├── src/
├── tests/
└── tools/
```

---

## 3. Build, Test, and Run

```powershell
# Debug build + unit tests
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Test

# Debug build + tests + interactive run
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Test -Run

# Release build (for benchmarks / match experiments)
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Test

# Clean build
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Clean -Test
```

---

## 4. Workflow and Documentation Rules

1. **Design First, Implement Second**: Update `docs/spec/rules.md` and `docs/design/architecture.md` before changing functionality or adding new strategies.
2. **Rule Verification First**: Always verify Renju rules (false 3-3, same-line 4-4, exact-five priority, White overline win) and protocol parsing with unit tests in `tests/`.
3. **Experiment Logging**: Whenever modifying search algorithms, heuristics, or time management, create a dedicated experiment file (`001-*.md`) under `docs/experiments/` and update the summary table in `docs/experiments/README.md`.
4. **Code Quality**: Follow C++20 standards and maintain 0 warnings (`/W4` / `-Wall -Wextra`).
