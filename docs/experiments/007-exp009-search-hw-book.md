# EXP-009: `v6_exp009` (Search Soundness Fixes + O(1) Gating / Safe RFP / Threat-Aware + Deferred TT-Move / Line Cache / Branchless Proximity + D4 `OpeningBook` + `--level 1..5`)

- **Date**: 2026-11-30
- **Test Subject**: `v6_exp009` (`--no-book` pure engine comparison) vs baseline `v5_exp008` (`build/baseline/omok_bot_v5_exp008.exe`)
- **Build**: `Release` (CMake IPO/LTO, MSVC C++20 `/W4` 0 warnings, single-threaded, 100% portable standard C++20, 0% ML/NN)
- **Historical record**: the original local executables are not distributed.

---

## 1. Changes

1. **Shared Foundation (`ISearchEvaluator` & `IncrementalPatternEvaluator`)**:
   - Added O(1) `ISearchEvaluator::tacticalSummary(Stone)` (`ownFive/oppFive/ownFour/oppFour/ownOpenThree/oppOpenThree/ownClosedThree/oppClosedThree`).
   - Added a 4,096-slot Direct-Mapped line pattern cache to `IncrementalPatternEvaluator` (memoized on the padded 64-bit `raw` bitline).
2. **`EXP-009a` (Search Soundness & Depth Recovery)**:
   - **Counter-4 Turn Bug Fix** (`src/vcf_search.cpp` `findWinningVctInPlace`): fixed a bug that gave the attacker two consecutive turns after an opponent counter-four + attacker forced block (now verifies follow-up forced reply only when a new four is created; otherwise delegates conservatively to Alpha-Beta).
   - **`qsearch` O(1) Gating** (`src/vcf_strategy.cpp`): evaluates `stand-pat` before `generateForSearch()` when `ownFive == oppFive == ownFour == oppFour == 0`, skipping candidate generation entirely when `qDepth >= 2` or `ownOpenThree == 0 && oppOpenThree == 0`.
   - **Root PVS `secondBestScore` & Aspiration Fail-High Promotion**: uses full-window at `depth == 1` for initial score, preserves relative order of fail-low moves at `depth >= 2` without polluting `secondBestScore` (fixing `TimeManager` early stopping), and immediately `std::rotate`s `provenFailHighMove` to `rootOrder[0]` on Aspiration fail-high.
3. **`EXP-009b` (Safe Pruning)**:
   - **Pre-`generateForSearch()` Safe RFP**: when `!isPvNode && depth <= 3 && |beta| < kMateThreshold` in a strictly quiet position (`ownFive == oppFive == ownFour == oppFour == oppOpenThree == ownOpenThree == 0`, preventing Black false open-three `+35000` mis-cutoffs), cuts off immediately if `staticEval - depth * 1800 >= beta`.
   - **Threat-Aware Pruning**: when `!isPvNode && status == Normal && oppOpenThree > 0 && ownFour == 0 && oppFour == 0`, searches only `score >= 2200` (including `W.BBB.` 2880-point defenses) + `ttMove` at `depth <= 2` (with `legalTried > 0` guard), and applies LMR `+2` to non-defensive moves at `depth >= 3`.
4. **`EXP-009c` (Portable HW Optimization + D4 `OpeningBook` + `--level 1..5`)**:
   - Branchless bit operations in `Board::updateProximity` (`src/board.cpp`).
   - **Deferred Move Generation (TT-Move First)**: when `ownFive == oppFive == ownFour == oppFour == 0`, tries a legal `ttMove` before `generateForSearch()`, skipping full move generation on beta cutoff.
   - **SRP D4 `OpeningBook`** (`include/omok/opening_book.hpp`, `src/opening_book.cpp`): D4 8-symmetry normalization + long-think (10-15 s) verified 3-ply openings + `--no-book` toggle.
   - **Difficulty `--level 1..5` Presets** (`include/omok/cli_options.hpp`, `src/cli_options.cpp`, `tools/server/engine.py`, `tools/server/static/index.html`): Lv.1 `greedy`, Lv.2 `vcf --nodes 1500` (VCF/Book off), Lv.3 `8K`, Lv.4 `35K`, Lv.5 `2.0s` full power synced with the web UI.
5. **Independent Code Review Fixes**:
   - 0 Critical issues. Added `capStageNodes(12000ULL)` to Defense VCF counter-4 sub-search and alternating-color validation for `OpeningBook` lines.

---

## 2. Quantitative Results

### (1) STC Screening (`rif26` 52 games, Book OFF, `250/135ms`, `limit=500ms`, `workers=4`)

| Bot | W-L-D | Win Rate | Score | Black (W-L-D / %) | White (W-L-D / %) | Avg / Max (ms) | Timeouts / Foul / Crash | Avg Depth | Avg NPS |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **v6_exp009** (A) | **32-19-1** | **61.5%** | **62.5%** | **19-6-1 (73.1%)** | **13-13-0 (50.0%)** | 132.6 / 273.0 | **0 / 0 / 0** | **5.51** | **347,260** |
| **v5_exp008** (B) | 19-32-1 | 36.5% | 37.5% | 13-13-0 (50.0%) | 6-19-1 (23.1%) | 133.4 / 281.8 | 0 / 0 / 0 | 4.67 | 159,317 |

- **Pentanomial (26 pairs)**: `LL=3, LD=0, WL/DD=13, WD=1, WW=9` | **Elo**: **`+88.7 +/- 100.9`** (`95% CI: [-4.6, +197.1]`) | **LOS: `97.5%`**
- **Speed / Depth**: NPS **2.18x** (`159.3K -> 347.3K`), avg depth **`+0.84 ply`** (`4.67 -> 5.51`).

### (2) Final LTC Real-Time Certification (`rif26` 52 games, Book OFF, **2,000 ms limit**, `workers=1` solo run)

| Bot | W-L-D | Win Rate | Score | Black (W-L-D / %) | White (W-L-D / %) | Avg Time (ms) | Max Time (ms) | >=1800ms Warn | Timeouts / Foul / Crash | Avg Depth | Avg NPS |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **v6_exp009** (A) | **35-17-0** | **67.3%** | **67.3%** | **21-5-0 (80.8%)** | **14-12-0 (53.8%)** | **770.3** | **1725.3** | **0** | **0 / 0 / 0** | **6.33** | **227,241** |
| **v5_exp008** (B) | 17-35-0 | 32.7% | 32.7% | 12-14-0 (46.2%) | 5-21-0 (19.2%) | 796.5 | 1683.0 | 0 | 0 / 0 / 0 | 5.83 | 114,733 |

- **Pentanomial (26 pairs)**: `LL=1, LD=0, WL/DD=15, WD=0, WW=10`
- **Elo**: **`+125.4 +/- 92.5`** (**`95% CI: [+41.6, +226.5]`**) | **LOS: `99.9%`**
- **End Reasons**: `FIVE_IN_A_ROW` 52 games, `FORBIDDEN_BLACK` 0, `TIMEOUT` 0, `INVALID_MOVE` 0, `CRASH` 0.

### (3) `OpeningBook ON` Smoke Test (`opening=none` 4 games, `250/135ms`)
- `v6_book_on` vs `v5_exp008`: 2W-2L-0D (Black 2-0 clean wins in 21 moves, avg move time `91.1 ms` vs `120.0 ms`, 0/0 timeouts/fouls).

---

## 3. Analysis and Conclusion

- **Statistical Certainty (LOS 99.9%)**: in a pure-engine comparison with `OpeningBook` disabled (`rif26` 52 games, 2,000 ms solo run), `v6_exp009` beat `v5_exp008` by **`+125.4 Elo` (95% CI `[+41.6, +226.5]`, `LL=1` vs `WW=10`)**, bringing cumulative gain over `v4_base` to roughly **`+307 Elo`**.
- **Nearly 2x NPS & +0.50 to +0.84 Ply Depth**: the combination of `qsearch` O(1) gating, Deferred TT-Move, pre-`generateForSearch` safe RFP, 4,096-slot line cache, and branchless `updateProximity` delivered **1.98x** LTC NPS (`114.7K -> 227.2K`) and **`+0.50 ply`** depth (`5.83 -> 6.33`).
- **White Defense Breakthrough**: White win rate exceeded 50% at **`53.8% (14-12)`** (vs `v5_exp008` White `19.2%`).
- **Time Control Stability**: average move time `770.3 ms` (`-26.2 ms` vs `v5_exp008`), `Max Time = 1,725.3 ms`, 0 warnings (>=1,800 ms), 0 timeouts/fouls.
