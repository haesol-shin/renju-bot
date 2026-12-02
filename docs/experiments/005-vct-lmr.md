# EXP-005: 1-Step Attack VCT Proof Solver + Tiered LMR

- **Date**: 2026-11-30
- **Test Subject**: `v4_exp005` (1-Step attack VCT + tiered LMR) vs baseline `v4_exp004`
- **Build**: `Release` (MSVC C++20 `/W4` 0 warnings, single-threaded, portable C++20)
- **Historical record**: the original local executables are not distributed.

---

## 1. Hypothesis

- Loss review from `EXP-003`/`EXP-004` showed that the main causes of defeat were **open-three -> forced reply -> VCF (VCT)** combinations rather than pure VCF, along with horizon loss in deep non-tactical branches.
- Combining a 100% sound **1-Step Attack VCT** solver within the remaining VCF budget (<=90 ms; `Open-3 -> verify all axis defenses and opponent counter-fours -> proven VCF win`) with **2-ply tiered LMR** on late non-PV moves (with full-depth re-search on fail-high) should improve win rate over `v4_exp004` while maintaining 0 timeouts / 0 fouls.

---

## 2. Changes

1. **`include/omok/vcf_search.hpp`, `src/vcf_search.cpp`**:
   - Added `VcfSearcher::findWinningVctInPlace()`: checks top 10 open-three candidates for genuine legal open-four threats, returning a proven win only when every legal defense within +/-4 on the axis and every opponent counter-four is refuted by a 10-ply VCF.
2. **`src/vcf_strategy.cpp`**:
   - Added stage `2c. 1-Step Attack VCT` (runs when `!opponentHadVcf`, capped at `min(90ms, remaining)` within the VCF budget).
   - Tiered LMR in `negamax`: applies 2-ply reduction on non-tactical moves with `legalTried >= 8 && nextDepth >= 4 && !isPvNode` (full-depth re-search if score exceeds alpha).

---

## 3. Quantitative Results

### Match Result: `v4_exp005` vs `v4_exp004` (20 games, opening=`suite`, limit=`2000ms`)

| Bot | W-L-D | Win Rate | Black (W-L-D / %) | White (W-L-D / %) | Avg Time (ms) | Max Time (ms) | >=1800ms Warn | Timeouts / Foul / Crash | Avg Depth | Avg Cands | Avg NPS |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **v4_exp005** (A) | **12-8-0** | **60.0%** | **8-2-0 (80.0%)** | **4-6-0 (40.0%)** | 716.2 | **1669.6** | **0** | **0 / 0 / 0** | 6.46 | 55.1 | 259,212 |
| **v4_exp004** (B) | 8-12-0 | 40.0% | 6-4-0 (60.0%) | 2-8-0 (20.0%) | 713.6 | 1669.8 | 0 | 0 / 0 / 0 | 6.70 | 56.2 | 288,632 |

- **Pentanomial (10 pairs)**: `4 WW, 0 WD, 4 WL, 0 LD, 2 LL` (20 games alone has a wide 95% CI; motivates introducing `rif26` and SPRT).
- **End Reasons**: `FIVE_IN_A_ROW` 20 games (Game 12 was a 111-move battle), `FORBIDDEN_BLACK` 0, `TIMEOUT` 0, `CRASH` 0.

---

## 4. Analysis and Next Actions

- **Positive Signal**: 12-8 (60.0%) overall (Black 8-2 / 80%, White 4-6 / 40% vs baseline White 20%), 0 warnings (>=1,800 ms), max time `1,669.6 ms`.
- **Identified Bottleneck**: `VcfSearcher` internals (`analyzeMoveThreats`, `collectFourCreatingMoves`, `generateFourCandidates`) did not yet use `Board` bitlines/bitmasks, costing `-0.24 ply` average depth during VCT search.
- **Next Actions**:
  1. Upgrade `tools/arena.py` with **RIF 26 openings (`rif26`) + Pentanomial / Elo CI / LOS / SPRT + `--workers`** to statistically resolve +25 to +50 Elo gains.
  2. **`EXP-006` (HW/Cache Full Suite)**: LTO/IPO + evaluator Undo stack + 128KB LUT + 4-Way 64B TT + `isForbidden` fast first-filter + `VcfSearcher` bitline migration.
