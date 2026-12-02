# AI Search and Performance Experiments (EXPERIMENTS)

Quantitative record of pure C++ search algorithm and rule-based heuristic improvements.

---

## 1. Benchmark Environment and Criteria

- **Target Environment**: Windows x64, CPU-only (reference machine: Intel i9-11900K, 64GB RAM)
- **Build Configuration**: `Release` (`scripts/build.ps1 -Config Release`)
- **Time Limit**: **strict 2.0 s per turn** (hard cutoff target <= 1.65 s, Max Time < 1.90 s)
- **Evaluation Method**:
  1. **Tactical / Rule Puzzle Suite**: Pass rate on Renju edge cases + 5-in-a-row / 4-3 / VCF winning and defensive puzzles
  2. **Arena Symmetric Opening Matches**: 10 distinct 3-move openings x alternating sides = 20 games (or N games) automated matches
  3. **Core Metrics**: Win rate (Black/White split), fouls/timeouts (must be 0), average/max move time (ms), average search depth, average candidate count, NPS

---

## 2. Experiment Summary Table

| ID | Date | Strategy / Changes | Baseline | Win Rate (Black/White) | Avg Time | Max Time | Timeouts/Fouls | Details |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **EXP-001** | 2026-11-29 | `v2 (alphabeta)`: Negamax + Alpha-Beta (d=4) + fast candidate generation / threat ordering | `v1 (greedy)` | **100.0%** (20-0-0; Black 100.0% / White 100.0%) | 4.1 ms | 20.7 ms | 0 / 0 | [001-v2-vs-v1.md](./001-v2-vs-v1.md) |
| **EXP-002** | 2026-11-29 | `v3 (id_tt)`: Iterative Deepening + 32MB pre-touch TT + 4-line incremental eval + PVS/Aspiration/Killer/History | `v2 (alphabeta)` | **100.0%** (20-0-0; Black 100.0% / White 100.0%) | 725.2 ms | 1677.3 ms | 0 / 0 | [002-v3-vs-v2.md](./002-v3-vs-v2.md) |
| **EXP-003** | 2026-11-29 | `v4 (vcf)`: Attack/defense VCF (<=400ms) + opening heuristics + White forbidden-move trap + tiered tactical ordering + immediate winning cutoff | `v3 (id_tt)` | **70.0%** (14-5-1, score 72.5%; Black 70.0% / White 70.0%) | 847.9 ms | 1672.3 ms | 0 / 0 | [003-v4-vs-v3.md](./003-v4-vs-v3.md) |
| **EXP-004** | 2026-11-30 | `v4_exp004`: 4-direction 64-bit bitlines + 65,536 LUT + `<bit>` proximity traversal + inline `Board` (1.98x NPS) | `v4_base` | **65.0%** (13-7-0; Black 80.0% / White 50.0%) | 720.4 ms | 1669.3 ms | 0 / 0 | [004-bitboard-lut.md](./004-bitboard-lut.md) |
| **EXP-005** | 2026-11-30 | `v4_exp005`: 1-Step attack VCT proof searcher (<=90ms) + graduated LMR | `v4_exp004` | **60.0%** (12-8-0; Black 80.0% / White 40.0%) | 716.2 ms | 1669.6 ms | 0 / 0 | [005-vct-lmr.md](./005-vct-lmr.md) |
| **EXP-006~008** | 2026-11-30 | `v5_exp008`: IPO/LTO + Undo evaluator + 128KB LUT + forbidden pre-filter (10.7x) + 4-Way TT + QSearch + `TimeManager` + defense VCT + Black/White asymmetric eval (`rif26` 52 games, **+182.1 Elo, LOS 100.0%**) | `v4_base` | **73.1%** (38-13-1, score 74.0%; Black 84.6% / White 61.5%) | 749.2 ms | 1737.9 ms | 0 / 0 | [006-v5-full-opt.md](./006-v5-full-opt.md) |
| **EXP-009** | 2026-11-30 | `v6_exp009`: Counter-four bugfix + QSearch O(1) gating + Root PVS/Aspiration + safe RFP/Threat-Aware + Deferred TT-Move + line cache + branchless Proximity + D4 `OpeningBook` + `--level 1..5` (`rif26` 52 games Book OFF, **+125.4 Elo, LOS 99.9%**, 1.98x NPS) | `v5_exp008` | **67.3%** (35-17-0; Black 80.8% / White 53.8%) | 770.3 ms | 1725.3 ms | 0 / 0 | [007-exp009-search-hw-book.md](./007-exp009-search-hw-book.md) |
| **EXP-010** | 2026-11-30 | A/B verification: rejected 2D combo (`-20.1`) & NMP (LTC `+0.0`); adopted `scanLine` 1-gap bugfix + History Gravity + D4 4-5 ply `OpeningBook` (d12-14 verified, 88 positions) + Web UI slider/review upgrade | `v6_exp009` | 50.0% (LTC 25-25-2; NMP disabled) | 834.9 ms | 1789.5 ms | 0 / 0 | [008-exp010-eval-search-book.md](./008-exp010-eval-search-book.md) |
| **EXP-011** | 2026-12-02 | `m1w1 (1eca456)`: VCF counter-four continuation + VCT counter-four cap removal & AND re-entry + White open-3 forbidden trap + multi-step VCT (`maxVctDepth=3`) + 225-cell VCF candidates. Leaf VCF rejected via `kEnableLeafVcf=false` (`g2_m13_win` 1000ms->88ms) | `v6_exp010` | **48.9%** (394-406-6; Elo -5.2 +/- 12.7, LOS 21.2%, H0 accepted) | 188.9 ms | - | 0 / 0 | [009-m1-wave1-vct-leafvcf.md](./009-m1-wave1-vct-leafvcf.md) |

---

## 3. Rules for Adding New Experiments

- Filename: `docs/experiments/001-<short-name>.md`, `002-<short-name>.md` ...
- Required sections: Hypothesis, Changes, Arena Settings (games/openings/time), Quantitative Results Table, Loss Analysis (blunder cases), Conclusion and Next Actions
