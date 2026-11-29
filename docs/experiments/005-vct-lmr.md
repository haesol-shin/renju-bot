# EXP-005: 1-Step Attack VCT Proof Searcher + Graduated LMR

- **Date**: 2026-11-30
- **Test Subject**: `v4_exp005` (1-Step attack VCT + graduated LMR) vs baseline `v4_exp004`
- **Build**: `Release` (MSVC C++20 `/W4` 0 warnings, single-threaded, portable C++20)

---

## 1. Hypothesis

- Post-mortem analysis of `EXP-003`/`EXP-004` losses showed that the main causes of defeat were **open-three -> forced response -> VCF (VCT)** combinations rather than pure continuous fours (VCF), along with horizon-effect depth loss in deep non-tactical branches.
- Combining a 100% sound **1-Step Attack VCT** (`Open-3 -> verify all axis defense points and opponent counter-fours -> forced VCF win`) within the remaining VCF budget (<= 90 ms) and **2-ply graduated LMR** on late non-PV moves (with full-depth re-search on fail-high) should further raise the win rate over `v4_exp004` while keeping timeouts/fouls at 0.

---

## 2. Changes

1. **`include/omok/vcf_search.hpp`, `src/vcf_search.cpp`**:
   - Added `VcfSearcher::findWinningVctInPlace()`: checks the top 10 open-three candidates for a legal open-four threat, and returns a proven win only when every legal axis +/-4 defense cell and every opponent counter-four still loses to a 10-ply VCF.
2. **`src/vcf_strategy.cpp`**:
   - Added step `2c. 1-Step Attack VCT` (when `!opponentHadVcf`, capped at `min(90ms, remaining)` within the remaining VCF budget).
   - Graduated `negamax` LMR: applies a 2-ply reduction to non-tactical moves with `legalTried >= 8 && nextDepth >= 4 && !isPvNode` (full-depth re-search if score exceeds alpha).

---

## 3. Quantitative Results

### Match Result: `v4_exp005` vs `v4_exp004` (20 games, opening=`suite`, limit=`2000ms`)

| Bot | W-L-D | Win Rate | Black (W-L-D / %) | White (W-L-D / %) | Avg Time (ms) | Max Time (ms) | >=1800ms Warn | Timeouts / Foul / Crash | Avg Depth | Avg Cands | Avg NPS |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **v4_exp005** (A) | **12-8-0** | **60.0%** | **8-2-0 (80.0%)** | **4-6-0 (40.0%)** | 716.2 | **1669.6** | **0** | **0 / 0 / 0** | 6.46 | 55.1 | 259,212 |
| **v4_exp004** (B) | 8-12-0 | 40.0% | 6-4-0 (60.0%) | 2-8-0 (20.0%) | 713.6 | 1669.8 | 0 | 0 / 0 / 0 | 6.70 | 56.2 | 288,632 |

- **Pentanomial (10 pairs)**: `4 WW, 0 WD, 4 WL, 0 LD, 2 LL` (20 games alone has a wide 95% CI, motivating a follow-up `rif26`/SPRT framework).
- **End Reasons**: `FIVE_IN_A_ROW` 20 games (Game 12 was a 111-move marathon), `FORBIDDEN_BLACK` 0, `TIMEOUT` 0, `CRASH` 0.

---

## 4. Analysis and Next Actions

- **Positive Signal**: Overall 12-8 (60.0%) advantage with 8-2 (80%) as Black and 4-6 (40%, vs baseline White 20%) as White; 0 warnings (>= 1,800 ms), max time `1,669.6 ms`.
- **Bottleneck Discovered**: `VcfSearcher` internals (`analyzeMoveThreats`, `collectFourCreatingMoves`, `generateFourCandidates`) do not yet use `Board` bitlines/bitmasks, causing VCT search to eat `-0.24 ply` of average search depth.
- **Next Actions**:
  1. Upgrade `tools/arena.py` with **RIF 26 openings (`rif26`) + Pentanomial / Elo CI / SPRT + `--workers`** to statistically distinguish +25 to +50 Elo gains with high confidence.
  2. **`EXP-006` (Full HW/Cache Suite)**: LTO/IPO + evaluator Undo stack + 128KB LUT + 4-Way 64B TT + `isForbidden` pre-filter + bitline-backed `VcfSearcher`.
