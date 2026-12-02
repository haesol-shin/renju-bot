# EXP-004: 4-Axis 64-Bit Bitlines + 65,536 LUT + `<bit>` Iteration Optimization

- **Date**: 2026-11-30
- **Test Subject**: `v4_exp004` (bitlines + LUT + inline `Board` + `<bit>` candidate iteration) vs baseline `v4_base` (final `v4` binary from `EXP-003`)
- **Build**: `Release` (MSVC C++20 `/W4` 0 warnings, single-threaded, 100% portable standard C++20)
- **Historical record**: the original local executables are not distributed.

---

## 1. Hypothesis

- Profiling `v4_base` (20-ply midgame position, 69 candidates):
  - `CandidateMoveGenerator::generateForSearch`: **5,274.7 ns/call** (dominant internal-node bottleneck)
  - `Board::makeMove + IncrementalPatternEvaluator + unmakeMove`: **279.6 ns/pair**
  - `RenjuRuleChecker::isForbidden`: **248.7 ns/call**
- Accelerating `generateForSearch` and `Board` access purely through data structures and portable C++20 optimizations **without changing any search algorithm or heuristic weight** should roughly double average NPS within the same 2.0 s budget, increase average search depth, and achieve **>= 55% win rate vs `v4_base`** with **0 timeouts / 0 fouls**.

---

## 2. Changes

1. **`include/omok/board.hpp`, `src/board.cpp`**:
   - Inlined `Board::at()`, `Board::isEmpty()`, and `Board::atUnchecked()` in the header.
   - Maintained 88 **2-bit padded 64-bit bitlines** (`uint64_t`, 5-cell wall padding `0b11` at both ends across 15 rows + 15 cols + 29 main diagonals + 29 anti-diagonals) incrementally in O(1) inside `makeMove`/`unmakeMove`; `window11(r, c, dir)` extracts an 11-cell window with a single shift.
   - Maintained 15-bit per-row incremental proximity bitmasks (`emptyRowMask_`, `adjBlackRowMask_`, `adjWhiteRowMask_`, `dist2RowMask_`), eliminating per-node full-board `buildProximityMask()` scans.
2. **`src/move_generator.cpp`**:
   - Built **`DirPotentialLut`** indexed by an 8-neighbor 16-bit key (`65,536 x 8B = 512 KB`, L2/L3 resident), compacting weights as `uint16_t` (all directional potential weights are multiples of 5), falling back to `evalWindow11Exact` only on the ~0.5% +/-5-cell overline/bridge edge cases for 100% bit-exact equivalence.
   - Used C++20 `<bit>` `std::countr_zero` in `generateForSearch()` and `generate()` to iterate directly over empty proximity cells, looking up both attack and defense scores from a single 4-axis bitline extraction.
3. **`src/win_checker.cpp`, `src/incremental_evaluator.cpp`**:
   - Switched `WinChecker` exact-five / overline detection to register bit operations on `Board::window11`.
   - Updated `IncrementalPatternEvaluator::updateLine()` to unpack directly from `Board`'s 64-bit bitlines.

### Micro-Profiling (Identical 20-Ply Midgame Position, 100% Bit-Identical Moves & Nodes)

| Metric | `v4_base` | `v4_exp004` | Speedup |
| --- | ---: | ---: | ---: |
| `generateForSearch` (69 cands) | `5,274.7 ns` | **`1,764.2 ns`** | **2.99x** |
| `make + eval + unmake` | `279.6 ns` | **`250.1 ns`** | **1.12x** |
| Single-position search NPS (`nodes=1,697`) | `242,428` | **`565,666`** | **2.33x** |

---

## 3. Arena Setup

This is the original command, not a recipe for a fresh checkout.

```powershell
python tools/arena.py `
  --bot-a build/exp004/omok_bot.exe `
  --bot-b build/baseline/omok_bot_v4_base.exe `
  --name-a v4_exp004 --name-b v4_base `
  --args-a "--strategy vcf --debug" `
  --args-b "--strategy vcf --debug" `
  --opening-suite --time-limit-ms 2000 --markdown
```

---

## 4. Quantitative Results

### Match Result: `v4_exp004` vs `v4_base` (20 games, opening=`suite`, limit=`2000ms`)

| Bot | W-L-D | Win Rate | Black (W-L-D / %) | White (W-L-D / %) | Avg Time (ms) | Max Time (ms) | >=1800ms Warn | Timeouts / Foul / Crash | Avg Depth | Avg Cands | Avg NPS |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **v4_exp004** (A) | **13-7-0** | **65.0%** | **8-2-0 (80.0%)** | **5-5-0 (50.0%)** | **720.4** | **1669.3** | **0** | **0 / 0 / 0** | **6.53** | 56.8 | **250,728** |
| **v4_base** (B) | 7-13-0 | 35.0% | 5-5-0 (50.0%) | 2-8-0 (20.0%) | 777.7 | 1671.8 | 0 | 0 / 0 / 0 | 6.18 | 55.4 | 126,844 |

- **End Reasons**: `FIVE_IN_A_ROW` 20 games (Game 12 was a 140-move marathon), `FORBIDDEN_BLACK` 0, `TIMEOUT` 0, `INVALID_MOVE` 0, `CRASH` 0.

---

## 5. Analysis and Conclusion

- **1.98x Real-Game NPS Gain (`126,844 -> 250,728`)**: pure portable C++20 optimization without any algorithmic change increased average depth by **`+0.35 ply`** (`6.18 -> 6.53`) while reducing average move time by `57.3 ms`.
- **65.0% Win Rate (13-7-0)**: Black 8-2 (80%) and White 5-5 (50% vs baseline White 20%) confirm substantial strength gain on both sides.
- **Next Action (`EXP-005`)**: leverage the 2x search speed to add midgame open-three threat sequences (VCT) and enhanced pruning/extensions.
