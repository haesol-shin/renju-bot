# EXP-011: M1 Wave1 Tactical Safety (VCF/VCT Omission Fixes + Multi-Step VCT, Leaf VCF Rejected)

- **Date**: 2026-12-02
- **Commit**: `1eca456` (`feat(m1-wave1)`)
- **Test Subject**: `test = m1w1` (commit `1eca456` build) vs baseline `base = v6_exp010`
- **Build**: `Release` (IPO/LTO, static CRT `/MT`, single-threaded, standard C++20, 0% ML/NN)

---

## 1. Hypothesis

In game-record analysis, our bot lost 2 out of 2 games. In the losing positions, defensive search missed the opponent's multi-step threat sequence (3->3->4->4), and increasing think time by 9x in the same position did not change the move chosen. Therefore, **fixing omissions in tactical search** was prioritized over adding time. We hypothesized that adding a short VCF at leaf nodes would catch forced wins beyond the search horizon.

---

## 2. Key Changes

1. **VCF Counter-Four Continuation**: When the defender's reply creates a four, continue the attacking VCF search (`src/vcf_search.cpp`).
2. **VCT Counter-Four Cap Removal + AND Re-entry**: Removed the previous cap that gave up if counter-fours exceeded 2, and re-entered attack proofs in an AND structure for every defensive reply.
3. **White Open-Three Forbidden Trap**: Treated cases where the sole blocking cell of White's four is a Black forbidden move as a trap (`isForbiddenPointTrap`, `defIsFbd` branch at defense nodes).
4. **Multi-Step VCT**: `VcfLimits::maxVctDepth = 3` (up to 3 open-three threat steps), expanding from the previous mostly 1-step search.
5. **VCF Candidate Buffer**: Changed the candidate array to a fixed `kMaxFourCands = 225` buffer (`candBuf_`, per ply) to eliminate candidate truncation.
6. **Leaf VCF (`kEnableLeafVcf`)**: At depth-0 nodes (both sides), when there is an open three or two closed threes and no existing fours/fives on the board, runs VCF capped at `kLeafVcfMaxPlies = 6`, `kLeafVcfMaxNodes = 64` -> **disabled via `false`**.
7. **Time Check Method**: Replaced the 512-node bitmask check with a `nextTimeCheck_` interval comparison (`checkTimeout`).

---

## 3. Rationale for Rejecting Leaf VCF

| Metric | Leaf VCF OFF (Adopted) | Leaf VCF ON (Rejected) |
| --- | --- | --- |
| NPS | Baseline | **-45% to -50%** |
| Puzzle `g1_m34_win` (3 runs) | **Pass** (5,6 / d9 / 999981) | **Failed all 3 runs** (3,5 / d8 / 547) |
| Blunders across 42 positions | 13 | 13 (unchanged) |

- Enabling leaf VCF cut NPS roughly in half and caused the game-record blunder puzzle to fail.
- Batch comparison across 42 positions showed no reduction in blunder count, yielding no measurable benefit.
- Conclusion: Kept the code in this commit but disabled it with **`kEnableLeafVcf = false`**. Re-evaluation deferred until after E5.

---

## 4. Puzzle Results

| Puzzle | Result | Notes |
| --- | --- | --- |
| Existing puzzles | **4/4 pass** | - |
| `g2_m13_win` | Solved | Solve time approx. **1000 ms -> 88 ms** (VCT winning proof) |
| `g1_m34_win` | Pass (with Leaf VCF OFF) | Fails with Leaf VCF ON (Section 3) |

---

## 5. Soundness Fuzz

- VCT `found` verdicts: **682**
- Playouts: **27,280**
- Broken proofs (marked `found` then refuted): **0**

---

## 6. SPRT Results

- **Setup**: STC, both sides `--nodes 200000`, `rif26` openings, pentanomial statistics, H0 = Elo 0, H1 = Elo 10 (SPRT decision).

| Metric | Value |
| --- | --- |
| Games | **806** |
| Record (test perspective) | **394 W - 406 L - 6 D** |
| Win Rate (test) | **48.9%** |
| Elo | **-5.2 +/- 12.7** (95% CI [-17.9, +7.5]) |
| LOS | **21.2%** |
| LLR | **-2.35** |
| Verdict | **H0 accepted** |
| Pentanomial (LL / LD / WL+DD / WD / WW) | 29 / 6 / 342 / 0 / 26 |
| Avg Time | test **188.9 ms** / base **155.3 ms** |
| Timeouts / Fouls / Crashes | **0 / 0 / 0** |

---

## 7. Analysis and Conclusion

- **No Strength Gain Detected**: There is no evidence that `m1w1` outperforms `v6_exp010` in match win rate, and the negative point estimate (-5.2 Elo) includes 0 in its CI. H0 could not be rejected.
- **Statistical Power Limit**: Roughly 85% (342/403) of pentanomial pairs were WL/DD (1:1 split pairs), indicating low opening diversity and low per-pair information. A more diverse opening set is being prepared in Q5.
- **Tactical Gain Confirmed, Match Gain Unconfirmed**: Multi-step VCT sped up solving `g2_m13_win` from 1000 ms to 88 ms with 0 broken proofs in soundness fuzzing, but there is no evidence yet that it translates to match win-rate improvement.
- **Time Overhead**: Average move time increased by roughly +33.6 ms (`155.3 ms -> 188.9 ms`, relative to baseline).

---

## 8. Next Actions

1. **E3**: Merge root safety verification (checking opponent forced wins for each top candidate), then run LTC SPRT.
2. **Q5**: Complete the diverse opening suite and re-measure statistical power (reducing 1:1 pair bias).
3. **Leaf VCF**: Re-evaluate after E5; keep `kEnableLeafVcf = false` until then.
