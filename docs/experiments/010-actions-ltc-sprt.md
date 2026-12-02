# EXP-012: Real-Clock SPRT on GitHub Actions (Pondering, Root Safety, df-pn)

- **Date**: 2026-12-02
- **Runner**: GitHub Actions `windows-latest` (4 vCPU), `.github/workflows/sprt.yml` with `mode=ltc`
- **Build**: `Release`, standard C++20, no ML/NN

---

## 1. Hypothesis

Three features trade search time for something else, so the node-fixed STC
runs could not judge them:

1. **Pondering**: keeps searching on the opponent's turn; STC disables it.
2. **Root safety** (root safety filter, pass-threat gating, final-move
   post-verification): reserves up to about 260 ms of every move for
   post-verification and up to 220 ms for the root filter, so the main search
   loses depth.
3. **df-pn attack VCT** (depth 3): proves deeper VCTs in the same time; STC
   gave +3.3 +/- 7.9 Elo over 1,920 games (inconclusive).

## 2. Arena Setup

- 20 shards x 60 games = **1,200 games** per test, balanced openings,
  disjoint per shard, colors swapped per pair.
- `--preset ltc`: 1,650 ms engine budget, 2,000 ms arena limit,
  `--threads 2`, 2 games per runner, pondering on unless disabled.
- SPRT: Elo0 = 0, Elo1 = 10, alpha = 0.05, beta = 0.10 (pentanomial).

## 3. Results

| Test | Test vs Base | Elo (95% CI) | LLR | Verdict |
|---|---|---|---|---|
| Pondering | `main` vs `main --no-ponder` | **+38.1** [+23.1, +53.2] | +5.53 | **H1 accepted** |
| Root safety | `main` vs root safety off | **-21.2** [-35.8, -6.6] | -4.65 | **H0 accepted** |
| df-pn attack VCT | df-pn on vs `main` | -4.3 [-18.3, +9.6] | -1.84 | inconclusive |

- Timeouts, forbidden moves, invalid moves, crashes: 0 in all runs.
- Maximum move time: 1,684 ms (no move at or above 1,800 ms).
- End reasons: 1,191 five-in-a-row and 9 draws per run.

## 4. Conclusion and Next Actions

- **Pondering stays on.**
- **Root safety is disabled** (`kEnableRootSafetyFilter`,
  `kEnablePostVerification`, `kEnablePassThreatGating` = `false`). Its time
  reserve costs more than the blunders it catches. The puzzle
  `g1_m33_avoid` needs a roughly 0.6 s VCT proof, beyond the old reserve
  anyway; it stays as a known hard case under the production clock.
- **df-pn stays opt-in**; the experiment branch was dropped.
- Next: mine lost games from Actions artifacts and external engines for new
  regression puzzles instead of judging by win rate alone.
