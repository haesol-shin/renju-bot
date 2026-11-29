# renju-bot (Renju AI)

A C++20 object-oriented Renju game engine and pure-search AI bot, together with match and analysis tools (arena and live match server).

---

## Quick Start

On Windows (Visual Studio BuildTools / MSVC + CMake + Ninja):

```powershell
# Debug build + unit tests
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Test

# Release build (for benchmarks / matches)
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Config Release -Test

# Build + test + run
pwsh -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Test -Run
```

---

## Project Structure

```text
renju-bot/
├── README.md
├── AGENTS.md                       # Agent workflow guidelines and rules
├── CMakeLists.txt                  # C++20 CMake build configuration
├── scripts/
│   └── build.ps1                   # One-command build/test/run script
├── docs/
│   ├── spec/
│   │   └── rules.md                # RIF Renju rules, protocol, and coding rules
│   ├── design/
│   │   └── architecture.md         # OOP architecture, class responsibilities, design patterns
│   └── experiments/
│       └── README.md               # AI search/evaluation benchmark criteria and experiment index
├── include/                        # C++ headers (standalone core)
├── src/                            # C++ sources (standalone core)
├── tests/                          # Rule, tactical, and protocol unit tests
└── tools/                          # (Planned) Match arena, web UI, remote bridge server
```

---

## Core Constraints Summary

- **Core Deliverables**: Pure C++20 source files (`include/`, `src/`) with zero external dependencies
- **Execution Environment**: Windows, CPU-only (no GPU), targeting desktop hardware (Intel i9-11900K, 64GB RAM)
- **Per-Turn Time Limit**: **strict 2.0-second limit per turn**
- **Algorithm Constraints**: External LLM APIs and **neural network (DL) / machine learning (ML) models are strictly prohibited** (pure C++ search + rule-based heuristics)
- **OOP Design**: SOLID principles (SRP separation) and design patterns (Strategy, Factory, Observer)
