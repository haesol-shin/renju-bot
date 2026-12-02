# EXP-010: Controlled A/B Verification (`scanLine` Bugfix + 2D Combo/NMP Rejection + History Gravity + D4 4-5 Ply `OpeningBook` + Web UI Upgrade)

- **Date**: 2026-11-30
- **Test Subject**: sequential A/B tests against baseline `v6_exp009` (`build/baseline/omok_bot_v6_exp009.exe`)
- **Build**: `Release` (CMake IPO/LTO, MSVC C++20 `/W4` 0 warnings, single-threaded, standard C++20, 0% ML/NN)
- **Historical record**: the original local executables are not distributed.

---

## 1. Experimental Design and A/B Results

| Sub-Experiment | Changes | Baseline (`rif26` 52 games, Book OFF) | Record (W-L-D) | Elo / LOS | Avg Depth / NPS | Decision |
| --- | --- | --- | --- | --- | --- | --- |
| **EXP-010a** | `scanLine` 1-gap `openThree` priority fix + 4 manual 2D combo eval weights | `v6_exp009` (STC 250/135ms) | 23-26-3 (47.1%) | `-20.1 Elo` / 31.8% | 5.47 / 410.6K | **Rejected 2D combo**, kept `scanLine` fix only |
| **EXP-010b (STC)** | `scanLine` fix + History Gravity + Safe NMP (`R=2/3`) | `v6_exp009` (STC 250/135ms) | **30-22-0 (57.7%)** | **`+53.9 Elo`** / 90.0% | 5.34 / 390.7K | Promoted to LTC 52 games |
| **EXP-010b (LTC)** | `scanLine` fix + History Gravity + Safe NMP (`R=2/3`) | `v6_exp009` (LTC **2,000 ms**, `workers=1`) | 25-25-2 (50.0%) | `+0.0 Elo` / 50.0% | **7.10** (+0.22) / **519.7K** | **Disabled NMP**, kept History Gravity & `scanLine` |

- **Timeouts / Fouls / Crashes**: **0 / 0 / 0** across all 156 STC/LTC games, LTC `Max Time = 1,789.5 ms`, **0** >=1,800 ms warnings.

---

## 2. D4 `OpeningBook` 4-5 Ply Expansion (Self-Engine 10 s Verification, Depth 12-14 Ply)

Using `v6_exp009 --no-book` at 10 s/move, added 9 independent 4-5 ply lines (total **11 independent lines = 88 D4-symmetric positions**):

| Line | Sequence | Verified Reply | Search Depth | Nodes | Score |
| --- | --- | --- | --- | --- | --- |
| `Book-Ind-4` | `(7,7)-(6,6)-(7,5)` | `(7,6)` | 13 | 5,265,920 | -886 |
| `Book-Dir-4` | `(7,7)-(7,8)-(9,8)` | `(8,9)` | 13 | 5,225,472 | -400 |
| `D9-Kagetsu-4` | `(7,7)-(7,8)-(6,8)` | `(5,9)` | 12 | 5,947,904 | -1,048 |
| `D10-Hogetsu-4` | `(7,7)-(7,8)-(6,9)` | `(6,8)` | 13 | 4,143,724 | -861 |
| `D4-Suigetsu-4` | `(7,7)-(7,8)-(6,7)` | `(8,7)` | 13 | 5,720,576 | -1,015 |
| `I4-Meigetsu-4` | `(7,7)-(6,8)-(8,9)` | `(7,9)` | 13 | 4,929,536 | -401 |
| `I3-Shogetsu-4` | `(7,7)-(6,8)-(7,9)` | `(7,8)` | 13 | 5,510,144 | -933 |
| `Book-Ind-5` | `(7,7)-(6,6)-(7,5)-(7,6)` | `(8,6)` | 14 | 5,544,960 | +914 |
| `Book-Dir-5` | `(7,7)-(7,8)-(9,8)-(8,9)` | `(6,7)` | 13 | 5,053,440 | +631 |

---

## 3. Analysis and Conclusion

- **Value of Controlled Rejection**: A/B testing cleanly filtered out manual 2D combo weights (`-20.1 Elo`) and high-depth NMP (`LTC +0.0 Elo`, where `+0.22 ply` depth gain was offset by 3-ply reduction tactical misses), preserving engine stability.
- **Accepted Changes**:
  1. `PatternEvaluator::scanLine` 1-gap `openThree` priority fix (Medium bug from independent review + unit tests).
  2. Stockfish-standard **History Gravity** (`[-16384, +16384]` asymptotic decay).
  3. **D4 `OpeningBook` 4-5 ply expansion** (11 independent lines = 88 positions, verified at depth 12-14 ply).
  4. **Web Analysis UI Upgrade**: separated bot executable / difficulty slider (`Lv.1`-`Lv.5`), JSON/JSONL game record import (drag & drop), board PNG export, and swap-sides rematch.
