# EXP-009: `v6_exp009` (Search Soundness Fixes + O(1) Gating / Safe RFP / Threat-Aware + Deferred TT-Move / Line Cache / Branchless Proximity + D4 `OpeningBook` + `--level 1..5`)

- **Date**: 2026-11-30
- **Test Subject**: `v6_exp009` (`--no-book` pure engine comparison) vs baseline `v5_exp008` (`build/baseline/omok_bot_v5_exp008.exe`)
- **Build**: `Release` (CMake IPO/LTO, MSVC C++20 `/W4` 0 warnings, single-threaded, 100% portable standard C++20, 0% ML/NN)

---

## 1. Key Changes

1. **Shared Foundation (`ISearchEvaluator` & `IncrementalPatternEvaluator`)**:
   - Added O(1) `ISearchEvaluator::tacticalSummary(Stone)` interface (`ownFive/oppFive/ownFour/oppFour/ownOpenThree/oppOpenThree/ownClosedThree/oppClosedThree`).
   - Added a 4,096-slot Direct-Mapped line pattern cache to `IncrementalPatternEvaluator` (memoizing by the padded 64-bit `raw` bitline key).
2. **`EXP-009a` (Search Soundness & Depth Recovery)**:
   - **Counter-four turn bugfix** (`src/vcf_search.cpp` `findWinningVctInPlace`): Fixed a bug that gave the attacker two consecutive turns right after an opponent counter-four + attacker forced block (when it is the opponent's turn); now continues forced-response verification only if the block creates a new four, otherwise conservatively delegates to Alpha-Beta.
   - **`qsearch` O(1) gating** (`src/vcf_strategy.cpp`): When `ownFive == oppFive == ownFour == oppFour == 0`, evaluates `stand-pat` before `generateForSearch()`, and completely skips candidate generation if `qDepth >= 2` or `ownOpenThree == 0 && oppOpenThree == 0`.
   - **Root PVS `secondBestScore` & Aspiration Fail-High Promotion**: Runs `depth == 1` full-window to establish initial scores, preserves relative ordering of fail-low moves at `depth >= 2`, prevents upper-bound clamping pollution of `secondBestScore` (restoring `TimeManager` early exits), and immediately `std::rotate`s `provenFailHighMove` to `rootOrder[0]` on Aspiration fail-high.
3. **`EXP-009b` (Safe Pruning)**:
   - **Pre-`generateForSearch()` Safe RFP**: When `!isPvNode && depth <= 3 && |beta| < kMateThreshold` in a completely non-tactical position (`ownFive == oppFive == ownFour == oppFour == oppOpenThree == ownOpenThree == 0`, preventing false-open-three `+35000` misjudgments for Black), immediately cuts off if `staticEval - depth * 1800 >= beta`.
   - **Threat-Aware Pruning**: When `!isPvNode && status == Normal && oppOpenThree > 0 && ownFour == 0 && oppFour == 0`, at `depth <= 2` searches only `score >= 2200` (including `W.BBB.` 2880-point blocks) + `ttMove` (with mandatory `legalTried > 0` guard), and applies LMR `+2` to non-defensive moves at `depth >= 3`.
4. **`EXP-009c` (Portable HW Optimization + D4 `OpeningBook` + `--level 1..5`)**:
   - Branchless bit-operation rewrite of `Board::updateProximity` (`src/board.cpp`).
   - **Deferred Move Generation (Try TT-move first)**: When `ownFive == oppFive == ownFour == oppFour == 0`, tries a legal `ttMove` before calling `generateForSearch()`, skipping candidate generation entirely on beta cutoff.
   - **SRP D4 `OpeningBook`** (`include/omok/opening_book.hpp`, `src/opening_book.cpp`): D4 8-symmetry canonicalization + 3-ply openings verified by long engine thinks (10-15 s) + `--no-book` toggle.
   - **Difficulty Presets `--level 1..5`** (`include/omok/cli_options.hpp`, `src/cli_options.cpp`, `tools/server/engine.py`, `tools/server/static/index.html`): Lv.1 `greedy`, Lv.2 `vcf --nodes 1500` (VCF/Book off), Lv.3 `8K`, Lv.4 `35K`, Lv.5 `2.0s` full power + 5-level Web UI sync.
5. **Independent Code Review Fixes**:
   - 0 Critical issues. Applied `capStageNodes(12000ULL)` to Defense VCF counter-four sub-searches and added alternating-color validation to `OpeningBook` move sequences.

---

## 2. Quantitative Results

### (1) STC Initial Screening (`rif26` 52 games, Book OFF, `250/135ms`, `limit=500ms`, `workers=4`)

| Bot | W-L-D | Win Rate | Score | Black (W-L-D / %) | White (W-L-D / %) | Avg / Max (ms) | Timeouts / Foul / Crash | Avg Depth | Avg NPS |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **v6_exp009** (A) | **32-19-1** | **61.5%** | **62.5%** | **19-6-1 (73.1%)** | **13-13-0 (50.0%)** | 132.6 / 273.0 | **0 / 0 / 0** | **5.51** | **347,260** |
| **v5_exp008** (B) | 19-32-1 | 36.5% | 37.5% | 13-13-0 (50.0%) | 6-19-1 (23.1%) | 133.4 / 281.8 | 0 / 0 / 0 | 4.67 | 159,317 |

- **Pentanomial (26 pairs)**: `LL=3, LD=0, WL/DD=13, WD=1, WW=9` | **Elo**: **`+88.7 +/- 100.9`** (`95% CI: [-4.6, +197.1]`) | **LOS: `97.5%`**
- **Speed / Depth**: NPS **2.18x** (`159.3K -> 347.3K`), average depth **`+0.84 ply`** (`4.67 -> 5.51`).

### (2) Final LTC Real-Time Verification (`rif26` 52 games, Book OFF, **2,000 ms rule**, `workers=1` standalone run)

| Bot | W-L-D | Win Rate | Score | Black (W-L-D / %) | White (W-L-D / %) | Avg Time (ms) | Max Time (ms) | >=1800ms Warn | Timeouts / Foul / Crash | Avg Depth | Avg NPS |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **v6_exp009** (A) | **35-17-0** | **67.3%** | **67.3%** | **21-5-0 (80.8%)** | **14-12-0 (53.8%)** | **770.3** | **1725.3** | **0** | **0 / 0 / 0** | **6.33** | **227,241** |
| **v5_exp008** (B) | 17-35-0 | 32.7% | 32.7% | 12-14-0 (46.2%) | 5-21-0 (19.2%) | 796.5 | 1683.0 | 0 | 0 / 0 / 0 | 5.83 | 114,733 |

- **Pentanomial (26 pairs)**: `LL=1, LD=0, WL/DD=15, WD=0, WW=10`
- **Elo**: **`+125.4 +/- 92.5`** (**`95% CI: [+41.6, +226.5]`**) | **LOS: `99.9%`**
- **End Reasons**: `FIVE_IN_A_ROW` 52 games, `FORBIDDEN_BLACK` 0, `TIMEOUT` 0, `INVALID_MOVE` 0, `CRASH` 0.

### (3) `OpeningBook ON` Smoke Test (`opening=none` 4 games, `250/135ms`)
- `v6_book_on` vs `v5_exp008`: 2W-2L-0D (Black 2-0 in 21 moves, avg move time `91.1 ms` vs `120.0 ms`, timeouts/fouls 0/0).

---

## 3. Analysis and Conclusion

- **Statistical Certainty (LOS 99.9%)**: In a pure engine comparison with `OpeningBook` disabled (`rif26` 52 games, 2,000 ms standalone run), achieved an overwhelming **`+125.4 Elo` (95% CI `[+41.6, +226.5]`, `LL=1` vs `WW=10`)** over the previous strongest `v5_exp008`, for a cumulative gain of roughly **`+307 Elo`** over `v4_base`.
- **Nearly 2x NPS & +0.50 to 0.84 ply Depth Gain**: Synergy between `qsearch` O(1) gating, Deferred TT-Move, pre-`generateForSearch` safe RFP, the 4,096-slot line cache, and branchless `updateProximity` delivered **1.98x NPS** (`114.7K -> 227.2K`) and **`+0.50 ply`** depth (`5.83 -> 6.33`) at LTC.
- **Major Improvement in White Defense**: White win rate reached **`53.8% (14-12)`**, exceeding 50% even as the disadvantaged second player (vs `v5_exp008` White `19.2%`).
- **Time Control Stability**: Average move time `770.3 ms` (`-26.2 ms` faster than `v5_exp008`), `Max Time = 1,725.3 ms`, 0 warnings (>= 1,800 ms), 0 timeouts/fouls.
