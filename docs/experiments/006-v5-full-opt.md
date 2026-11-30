# EXP-006 to 008 Combined: `v5_exp008` (HW/Cache Acceleration + 4-Way TT + Quiescence + `TimeManager` + Defense VCT + Black/White Asymmetric Eval)

- **Date**: 2026-11-30
- **Test Subject**: `v5_exp008` vs baseline `v4_base` (final `EXP-003` `v4` binary)
- **Build**: `Release` (standard CMake IPO/LTO, MSVC C++20 `/W4` 0 warnings, single-threaded, 100% portable standard C++20, 0% ML/NN)

---

## 1. Key Changes

1. **HW/Cache Acceleration (`EXP-006a/b`)**:
   - `CMakeLists.txt`: Enabled portable Release IPO/LTO via CMake `CheckIPOSupported`.
   - `IncrementalPatternEvaluator`: Marked `final` + Ply Undo stack (O(1) unmake restore, 50% reduction in eval work) + 8B `PackedCounts` (4 KB -> 1.15 KB L1D-resident).
   - `CandidateMoveGenerator`: Compressed `DirPotentialLut` from 512 KB -> 128 KB + templated `scoreMoveFast<bool>`.
   - `RenjuRuleChecker`: Zero-copy 4-axis pre-filter using `board.window11` before copying the 225B `board.grid()` (**`isForbidden` `384.8 ns -> 36.1 ns`, 10.7x speedup**).
   - `TranspositionTable`: 64B-aligned 4-Way `TTBucket` + branchless `(r<<4)|c` `packMove/unpackMove`.
   - `VcfSearcher`: `Board` row bitmask + `std::countr_zero` traversal; member candidate buffer (`candBuf_[24][64]`) eliminated 9.9 KB/ply stack frames and heap `subPv`.
2. **Search Accuracy & Time Allocation (`EXP-007`)**:
   - Two bugfixes: protected `isOpenThreeTactical` from `moveCap` + preserved Aspiration Fail-High proven move on timeout.
   - Tactical-only Quiescence Search at leaves (`depth == 0`, up to 4 q-plies, forced-four defenses + limited open-four extensions).
   - Countermove table + History Malus.
   - SRP `TimeManager` (`include/omok/time_manager.hpp`, `src/time_manager.cpp`): keeps `hardDeadline = 1,650 ms` invariant, early exit on stable PV (`~700 ms`), extends on PV instability or score drop (`~1,250 ms`).
   - Added optional `--nodes <N>` CLI option.
3. **Renju-Specific Tactics & Evaluation (`EXP-008`)**:
   - `VcfSearcher::analyzeOpponentVct`: Early detection of opponent 1-Step VCT and priority ordering of blocking moves (<= 60 ms within remaining VCF budget).
   - `PatternEvaluator::scoreSideForColor`: Black/White asymmetric Renju evaluation (Black's 3-3/4-4 restrictions vs White's legal 3-3, first-mover tempo) + `B..B` 2-gap open-two recognition.
4. **Evaluation Tooling Upgrade (`tools/arena.py`, `tools/renju_referee.py`)**:
   - Standard RIF 26 openings (`rif26`, 52 games) + Pentanomial statistics, Elo 95% CI, LOS, SPRT + `--workers` pair parallelization.

---

## 2. Quantitative Results

### (1) STC Initial Screening (`rif26` 52 games, 250 ms / 135 ms, `limit=500ms`, `workers=4`, ~3 min)

| Bot | W-L-D | Win Rate | Black (W-L-D / %) | White (W-L-D / %) | Avg / Max (ms) | Timeouts / Foul / Crash |
| --- | --- | --- | --- | --- | --- | --- |
| **v5_exp008** (A) | **36-16-0** | **69.2%** | **18-8-0 (69.2%)** | **18-8-0 (69.2%)** | 123.9 / 290.4 | **0 / 0 / 0** |
| **v4_base** (B) | 16-36-0 | 30.8% | 8-18-0 (30.8%) | 8-18-0 (30.8%) | 129.9 / 287.5 | 0 / 0 / 0 |

- **Pentanomial (26 pairs)**: `LL=4, LD=0, WL/DD=8, WD=0, WW=14` | **Elo**: **`+140.9`** (`95% CI: [+28.1, +293.7]`) | **LOS: `99.5%`**

### (2) Final LTC Real-Time Verification (`rif26` 52 games, **2,000 ms rule**, `workers=1` standalone run)

| Bot | W-L-D | Win Rate | Score | Black (W-L-D / %) | White (W-L-D / %) | Avg Time (ms) | Max Time (ms) | >=1800ms Warn | Timeouts / Foul / Crash |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **v5_exp008** (A) | **38-13-1** | **73.1%** | **74.0%** | **22-4-0 (84.6%)** | **16-9-1 (61.5%)** | **749.2** | **1737.9** | **0** | **0 / 0 / 0** |
| **v4_base** (B) | 13-38-1 | 25.0% | 26.0% | 9-16-1 (34.6%) | 4-22-0 (15.4%) | 828.3 | 1771.8 | 0 | 0 / 0 / 0 |

- **Pentanomial (26 pairs)**: `LL=2, LD=1, WL/DD=8, WD=0, WW=15`
- **Elo**: **`+182.1 +/- 132.7`** (**`95% CI: [+74.0, +339.4]`**) | **LOS: `100.0%`**
- **End Reasons**: `FIVE_IN_A_ROW` 51 games, `DRAW` 1 game (Game 52, **225-move full-board draw**), `FORBIDDEN_BLACK` 0, `TIMEOUT` 0, `INVALID_MOVE` 0, `CRASH` 0.

---

## 3. Analysis and Conclusion

- **Statistical Certainty (LOS 100.0%)**: Across all 52 games of the standard RIF 26 openings, achieved **`+182.1 Elo` (95% CI lower bound `+74.0 Elo`)**, proving an overwhelming strength increase.
- **Major Gains on Both Sides**: Black win rate reached `84.6% (22-4)`, and White win rate quadrupled from `15.4% -> 61.5% (16-9-1)`, confirming the practical impact of defense VCT, Quiescence, and asymmetric evaluation.
- **Faster and Safer Time Control**: Thanks to `TimeManager`, average move time actually decreased by `79 ms` (`828.3 ms -> 749.2 ms`), while across all 52 games including a 225-move full-board endgame, `Max Time = 1,737.9 ms`, with 0 warnings (>= 1,800 ms) and 0 timeouts/fouls.
