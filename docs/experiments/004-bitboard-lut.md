# EXP-004: 4-Direction 64-Bit Bitlines + 65,536 LUT + `<bit>` Traversal Optimization

- **Date**: 2026-11-30
- **Test Subject**: `v4_exp004` (bitlines + LUT + inline `Board` + `<bit>` candidate traversal) vs baseline `v4_base` (final `EXP-003` `v4` binary)
- **Build**: `Release` (MSVC C++20 `/W4` 0 warnings, single-threaded, 100% portable standard C++20)

---

## 1. Hypothesis

- Profiling results for `v4_base` (20-move middlegame position, 69 candidates):
  - `CandidateMoveGenerator::generateForSearch`: **5,274.7 ns/call** (overwhelming bottleneck of internal node time)
  - `Board::makeMove + IncrementalPatternEvaluator + unmakeMove`: **279.6 ns/pair**
  - `RenjuRuleChecker::isForbidden`: **248.7 ns/call**
- Accelerating `generateForSearch` and `Board` access using pure data-structure and portable C++20 optimizations **without changing a single search algorithm or heuristic weight** should roughly double average NPS within the same 2.0-second budget, increase search depth, and achieve **>= 55% win rate vs `v4_base`** with **0 timeouts / fouls**.

---

## 2. Changes

1. **`include/omok/board.hpp`, `src/board.cpp`**:
   - Inlined `Board::at()`, `Board::isEmpty()`, and `Board::atUnchecked()` in the header.
   - Incrementally maintained 88 **2-bit padded 64-bit bitlines** (`uint64_t`, 5-cell wall padding `0b11` on both ends) across 4 directions (15 rows + 15 cols + 29 main diagonals + 29 anti-diagonals) in O(1) during `makeMove`/`unmakeMove`. `window11(r, c, dir)` extracts an 11-cell window in a single shift.
   - Maintained incremental 15-bit per-row proximity bitmasks (`emptyRowMask_`, `adjBlackRowMask_`, `adjWhiteRowMask_`, `dist2RowMask_`), eliminating the full-board `buildProximityMask()` scan at every node.
2. **`src/move_generator.cpp`**:
   - Built **`DirPotentialLut`** indexed by an 8-neighbor 16-bit key (`65,536 x 8B = 512 KB`, L2/L3 resident), compacting weights as `uint16_t` since all directional potential weights are multiples of 5, and falling back to `evalWindow11Exact` only on the ~0.5% +/-5-cell overline/bridge edge cases to guarantee 100% bit-exact equivalence.
   - Updated `generateForSearch()` and `generate()` to iterate only over empty proximity cells via C++20 `<bit>` `std::countr_zero`, reading both attack and defense scores from a single 4-direction bitline extraction.
3. **`src/win_checker.cpp`, `src/incremental_evaluator.cpp`**:
   - Switched `WinChecker` five-in-a-row / overline checks to register bit operations on `Board::window11`.
   - Updated `IncrementalPatternEvaluator::updateLine()` to unpack directly from `Board`'s 64-bit bitlines.

### Micro-Profiling (Same 20-Move Middlegame Position, 100% Bit-Identical Moves and Nodes)

| Metric | `v4_base` | `v4_exp004` | Speedup |
| --- | ---: | ---: | ---: |
| `generateForSearch` (69 cands) | `5,274.7 ns` | **`1,764.2 ns`** | **2.99x** |
| `make + eval + unmake` | `279.6 ns` | **`250.1 ns`** | **1.12x** |
| Single-position search NPS (`nodes=1,697`) | `242,428` | **`565,666`** | **2.33x** |

---

## 3. Arena Setup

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

- **1.98x Real-Game NPS Gain (`126,844 -> 250,728`)**: Pure portable C++20 optimization without any algorithmic change increased average search depth by **`+0.35 ply`** (`6.18 -> 6.53`) while actually reducing average move time by `57.3 ms`.
- **65.0% Win Rate (13-7-0)**: Significant strength gain on both sides, scoring 8-2 (80%) as Black and 5-5 (50%, vs baseline White 20%) as White.
- **Next Action (`EXP-005`)**: Leveraging the 2x faster search speed, develop middlegame open-three continuous threat (VCT) search and refined search pruning / threat extensions.
