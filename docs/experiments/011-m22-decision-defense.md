# EXP-013: Decision-Time Defence Against Opponent VCF/VCT

- **Date**: 2026-12-04
- **Runner**: GitHub Actions `windows-latest` (4 vCPU), `.github/workflows/sprt.yml`
- **Branch**: `exp/m22-decision-defense` (base `main` at `2704bc4`)
- **Build**: `Release`, standard C++20, no ML/NN

---

## 1. Hypothesis

Mined Rapfi losses show positions where our search already sees the opponent's
forced win after the pass probe, yet the move it plays still allows it. The
earlier fix (branch `exp/m21-vcf-defense`) rechecked every root move against the
opponent's VCF before iterative deepening and fixed all six VCF puzzles, but
measured **-10.1 Elo [-24.2, +3.9]** at LTC (1,200 games, H0 accepted). The
cause was unknown. This experiment finds it and replaces the pre-filter with a
check on the move that is about to be played.

## 2. Why the Root Recheck Lost Elo

Evidence from the 1,200 games of the LTC run and from replaying its positions
(Test-side moves from turn 8, first 3,804 positions, 150k nodes, plus a
production-clock replay of 150 triggered positions):

| Question | Result |
|---|---|
| Move time | Test 683.6 ms vs Base 693.0 ms mean; 26.6% vs 27.7% of moves at the hard limit; max 1,686 ms vs 3,953 ms. No time cost. |
| How often does it run | Pass-VCF found in 1,295 of 3,804 positions (34%). |
| Recheck cost | Mean 9.4 ms, median 0.4 ms, p90 17 ms per triggered turn. Production clock (133 triggers): mean 9.8 ms, p90 21 ms, the 1/8-of-soft budget (mean 112 ms) was binding in 3 (2%). |
| Starved later stages | No. Attack VCT is skipped when the opponent has a VCF, in the baseline too, and the recheck ends inside the old VCF window. |
| Removed moves | 83% of the root list on average. All moves proven lost in 17% (nothing removed), one survivor in 2% (iterative deepening skipped, saves time), at most two in 19%, at most four in 42%. |
| Does it change the move | Only in 8 of 526 distinct triggered positions (1.5%, about 0.5% of all turns). |
| Was a removed move the best | An independent solver (VCF 30 plies/3M nodes, VCT depth 4, 3 s) judged the 8 changed positions: in 4 the baseline move lost by force and the new move did not; in 4 neither move was proven lost; in none was the new move lost. |

So the recheck is cheap and sound but acts on about 0.5% of turns. A mean effect
that small cannot be resolved by 1,200 games (the CI half-width is about 14
Elo); `-10.1 [-24.2, +3.9]` is consistent with a true effect near 0. No harm
mechanism was found. [INFERENCE] the point estimate was mostly noise.

The same replay shows why a root pre-filter is the wrong shape: in 42% of
triggered turns at most four moves survive, and the baseline search already
picks one of them. The fixable cases are those where the move ID settles on is
a proven loss.

## 3. Changes

`src/vcf_strategy.cpp`, `include/omok/vcf_strategy.hpp`:

1. **Signal**: the existing pass probe (opponent VCF, else opponent 1-step VCT).
   On quiet turns nothing is added.
2. **Verification of the move to play only**: after each completed iteration
   from depth 4, and once more after the Lazy SMP vote and any partial
   iteration, the best move is checked with `proveOpponentWinAfterMove`
   (opponent VCF, then VCT, 20 plies / 30k nodes and depth 3 / 35k nodes).
   Skipped when the score is already a mate for us.
3. **Replacement**: a proven loss is replaced by the next-ranked move
   (iteration top moves, then the root order), checked in turn, up to 12.
   Proven losses leave the root order so later iterations skip them. An
   aborted or unaffordable check counts as safe: the move stays.
4. **Budget**: a pool of 1/8 of the time left at the first check (capped at
   150 ms) and 120k nodes, shared by the whole turn; one check may use at most a
   quarter of the pool. The first version let one unresolved VCT drain the
   pool and left the puzzle `m_3478f4a2` unfixed under the clock. Nothing is
   reserved before iterative deepening.

## 4. Arena Setup

- STC: 16 shards x 120 games, fixed nodes, 1 thread.
- LTC: 20 shards x 60 games, 1,650 ms, 2 threads, pondering.
- SPRT: Elo0 = 0, Elo1 = 10, alpha = 0.05, beta = 0.10 (pentanomial).
- Test = `exp/m22-decision-defense` (`9380a29`), Base = `main` (`2704bc4`).

## 5. Results

| Run | Games | Test vs Base | Elo (95% CI) | LLR | Verdict |
|---|---|---|---|---|---|
| STC `47130885127` | 1,920 | 59-5-827-11-58 (pairs) | +0.7 [-7.1, +8.5] | -2.69 | H0 accepted |
| LTC `47134406139` | 1,200 | 595-589-16 | +1.7 [-12.1, +15.6] | -0.66 | inconclusive |
| LTC `47147015956` (same commit) | 1,200 | 577-614-9 | -10.7 [-24.8, +3.3] | -3.03 | H0 accepted |
| LTC `47151569762` (same commit) | 1,200 | 604-581-15 | +6.7 [-7.2, +20.6] | +0.33 | inconclusive |
| LTC pooled, 3 runs | 3,600 | 224-17-1320-21-218 (pairs) | **-0.8 [-8.8, +7.3]** | - | neutral |

- The same commit measured +1.7, -10.7 and +6.7 Elo in three LTC runs, so
  run-to-run noise is about +/-10 Elo at 1,200 games. That is the size of the
  -10.1 that rejected the root recheck.
- LTC: no timeouts, forbidden or invalid moves; maximum move time 1,710 ms,
  none above 1,800 ms. Mean move time 696-711 ms (Test) vs 696-711 ms (Base).

### Puzzles

| Suite | Before | After |
|---|---|---|
| 6 `refute-vcf` puzzles (`m_*`) | 1 pass, 5 fail | 6/6 (node mode and production clock) |
| 28 known-fail `r_*` (node mode, 1 thread) | 28 known-fail | 27 pass, `r_vct_074` still fails |
| 28 known-fail `r_*` (production clock, 2 threads) | 3 pass | 23 to 25 pass (varies by run) |

`g1_m33_avoid` is timing dependent in both builds (1,12 or 1,10 under the
clock); the deep VCT proof it needs is beyond the pool. The mined `r_*`
puzzles only check that the recorded blunder is avoided, not that the chosen
move survives.

### Replay of 526 distinct triggered positions (150k nodes)

| | Moves changed vs base | Base move lost by force, new move not | New move lost |
|---|---|---|---|
| Root recheck (M2.1) | 8 | 4 | 0 |
| Decision-time (this) | 21 | 14 | 0 |

Of 1,831 "lost" verdicts, an independent solver confirmed 1,827, left 2
unknown and contradicted 2 (both from one 127-ply position, found by a
1-2 node chain shortcut; not resolved). Of 463 "safe" verdicts it found a loss
after 3.

## 6. Conclusion and Next Actions

- **Cause of the earlier -10.1**: not cost, not a wrong removal. The recheck
  acted on about 0.5% of turns and the same-size effect appears as -10.7 and
  +6.7 in repeated runs of the new code. The estimate was noise around 0.
- **Decision-time defence is Elo-neutral** (-0.8 [-8.8, +7.3] over 3,600 LTC
  games; STC +0.7). It cannot reach H1 (+10) because it changes the move in
  about 4% of triggered positions (about 1.4% of turns); no SPRT of this size
  can show a gain that small.
- What it buys is correctness: 14 of 21 changed replay positions moved from a
  forced loss to a move the solver cannot refute, all 6 VCF puzzles and 27 of
  28 mined puzzles now pass, at no measurable time cost.
- **Recommendation**: merge as a no-harm tactical fix. The pooled interval
  excludes a loss beyond about 9 Elo, not a loss of a few.
- **Decision**: merged into `main` by owner exception to the H1-only
  rule, as a tactical correctness fix with a neutral Elo interval.
- Remaining gap: positions already lost earlier (most mined cases) and
  proofs beyond the pool, such as the 19-ply `g1_m33_avoid`. The two proof
  shortcuts the solver contradicted should be audited in
  `proveOpponentWinAfterMove`.
