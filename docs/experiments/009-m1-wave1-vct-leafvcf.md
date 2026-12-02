# EXP-011: M1 Wave1 Tactical Safety (VCF/VCT Fixes + Multi-Step VCT, Leaf VCF Rejected)

- **Date**: 2026-12-02
- **Commit**: `1eca456` (`feat(m1-wave1)`)
- **Test Subject**: `test = m1w1` (built from commit `1eca456`) vs baseline `base = v6_exp010`
- **Build**: `Release` (IPO/LTO, static CRT `/MT`, single-threaded, standard C++20, 0% ML/NN)

---

## 1. Hypothesis

In game review analysis, our bot lost 2 out of 2 games. In the losing positions, defensive search missed the opponent's multi-step threat sequence (3->3->4->4), and increasing think time by 9x in the same position did not change the chosen move. Therefore, **fixing gaps in tactical search** takes priority over simply adding time. We also hypothesized that running a short VCF at leaf nodes would catch forced wins beyond the horizon.

---

## 2. Changes

1. **VCF Defense Counter-4 Continuation**: continue attack VCF search when a defensive move creates a counter-four (`src/vcf_search.cpp`).
2. **VCT Counter-4 Cap Removal + AND Re-Entry**: removed the previous cap that aborted when counter-fours exceeded 2, and re-entered attacker proof search in an AND structure for every defensive reply.
3. **White 3 Forbidden Trap**: treat cases where Black's sole blocking cell against White's four is forbidden as a trap (`isForbiddenPointTrap`, defensive node `defIsFbd` branch).
4. **Multi-Step VCT**: `VcfLimits::maxVctDepth = 3` (up to 3 open-three threat steps), expanding beyond the previous 1-step focus.
5. **VCF Candidate Buffer**: changed candidate array to a fixed `kMaxFourCands = 225` per-ply buffer (`candBuf_`) to eliminate candidate truncation.
6. **Leaf VCF (`kEnableLeafVcf`)**: at depth-0 nodes (both sides), when holding an open three or two closed threes with no fours/fives on board, run VCF capped at `kLeafVcfMaxPlies = 6`, `kLeafVcfMaxNodes = 64` -> **disabled via `false`**.
7. Time check change: replaced 512-node bitmask check with `nextTimeCheck_` interval comparison (`checkTimeout`).

---

## 3. Leaf VCF Rejection Rationale

| Metric | Leaf VCF OFF (Accepted) | Leaf VCF ON (Rejected) |
| --- | --- | --- |
| NPS | baseline | **-45% to -50%** |
| Puzzle `g1_m34_win` (3 runs) | **PASS** (5,6 / d9 / 999981) | **FAIL 3/3** (3,5 / d8 / 547) |
| Blunders across 42 positions | 13 | 13 (unchanged) |

- Enabling leaf VCF roughly halved NPS and caused the game-blunder puzzle to fail.
- Batch evaluation across 42 positions showed no reduction in blunders.
- Conclusion: keep the code in this commit but disable it with **`kEnableLeafVcf = false`**. Re-evaluate after E5.

---

## 4. Puzzle Results

| Puzzle | Result | Notes |
| --- | --- | --- |
| Existing puzzles | **4/4 PASS** | - |
| `g2_m13_win` | Solved | Solve time **~1000 ms -> 88 ms** (VCT win proof) |
| `g1_m34_win` | PASS (with Leaf VCF OFF) | Fails when Leaf VCF ON (Section 3) |

---

## 5. Soundness Fuzz

- VCT `found` proofs: **682**
- Playouts: **27,280**
- Refuted proofs (false positives): **0**

---

## 6. SPRT Results

- **Setup**: STC, `--nodes 200000` on both sides, `rif26` openings, pentanomial statistics, H0 = Elo 0, H1 = Elo 10 (SPRT decision).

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

- **No Playing Strength Gain Detected**: there is no evidence that `m1w1` outperforms `v6_exp010` in match win rate; the negative point estimate (-5.2 Elo) includes 0 in its 95% CI, failing to reject H0.
- **Statistical Power Limit**: ~85% (342/403) of pentanomial pairs were WL/DD (1:1 splits), leaving little between-pair information due to limited opening diversity. A broader opening book is being prepared in Q5.
- **Tactical Improvement Verified, Match Gain Unverified**: multi-step VCT cut `g2_m13_win` solve time from 1000 ms -> 88 ms with 0 refutations in soundness fuzzing, but did not translate to higher match win rate yet.
- **Time Overhead**: average move time increased from 155.3 ms -> 188.9 ms (~+33.6 ms).

---

## 8. Next Actions

1. **E3**: integrate root safety checks (verify opponent forced wins for top candidates), then run LTC SPRT.
2. **Q5**: finish the diverse opening suite and re-measure statistical power (reduce 1:1 pair bias).
3. **Leaf VCF**: re-evaluate after E5; keep `kEnableLeafVcf = false` until then.
