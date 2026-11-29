# Rules and Protocol Reference (RULES)

This document specifies the RIF Renju rule details, I/O protocol, execution constraints, and open questions based on the project rules.

---

## 1. Board and Coordinate Rules

- Board size: `15 x 15`
- Coordinate system: top-left `(0, 0)` to bottom-right `(14, 14)`, in `(row, col)` order
- Validity: `0 <= r < 15 && 0 <= c < 15`, moves may only be placed on empty (`Empty`) intersections
- Separation of first-mover color and forbidden-move color:
  - Default configuration: `firstMoverStone = Black` (first mover = Black), `forbiddenStone = Black` (forbidden moves apply to Black)
  - The two concepts are kept separate so that any variation in first-mover color conventions can be switched safely via configuration alone.

---

## 2. Renju Rule Details (RIF Standard)

### 2.1 Win Conditions
- **Black**: Wins by forming **exact five** in a row along any of the 4 directions (horizontal, vertical, main diagonal `\`, anti-diagonal `/`).
- **White**: Wins by forming **five or more** in a row (5, 6, 7, etc.) along any of the 4 directions.
- **Exact-Five Priority Rule**: If Black places a stone that completes an **exact five in any direction**, it is **not a forbidden move and Black wins immediately**, even if 3-3, 4-4, or 6+ in a row (overline) occurs simultaneously in other directions.

### 2.2 Black's Three Forbidden Moves
Forbidden-move rules do not apply to White. When Black places a stone on an empty cell `(r, c)`, legality is checked in the following order:

1. **Exact-Five Priority Check**: If `(r, c)` completes an exact five in any direction, the move is **legal (win)**.
2. **Overline**: If `(r, c)` forms 6 or more consecutive stones in any direction, it is **forbidden (`Overline`)**.
3. **Double Four**: If placing a Black stone at `(r, c)` creates **2 or more valid fours containing `(r, c)`**, it is **forbidden (`DoubleFour`)**.
   - **Per-Line Four Counting Rule**: On a single directional line, let $S$ be the set of empty cells that would complete an **exact five (not an overline)** containing `(r, c)`:
     - $|S| = 0$: no four (0)
     - $|S| = 1$: **1 four** (closed four or broken four)
     - $|S| = 2$ and the two empty cells $p_1 < p_2$ satisfy $p_2 - p_1 = 5$ (i.e., 4 consecutive Black stones between them, `.BBBB.`): **1 open four (legal)**
     - Otherwise $|S| \ge 2$ (e.g., `B.BBB.B`, `BB.BB.BB`, `BBB.B.BBB`, with distance $\le 4$): **2 fours on the same line -> immediate double-four foul**
   - Because any winning point $p$ of a four forms an exact five in that direction, it wins immediately by the exact-five priority rule and requires no recursive forbidden-move check in other directions.
4. **Double Three**: If placing a Black stone at `(r, c)` creates **2 or more valid open threes (Open Three) containing `(r, c)`**, it is **forbidden (`DoubleThree`)**.
   - **Definition of Open Four (Straight Four)**: 4 consecutive Black stones with both adjacent endpoints empty, where placing a Black stone at either endpoint forms an **exact five without overline** (`[!B] . B B B B . [!B]`). A broken four is not an open four.
   - **Definition of Valid Open Three**: On a single directional line, adding 1 Black stone at an empty cell $p$ creates an **open four** containing `(r, c)`, and **$p$ itself is not a forbidden move for Black**.
   - **At Most One Per Line**: Even if both $p_1$ and $p_2$ form an open four (such as `. . B B B . .`), a single line counts as **at most 1 open three**, and it is counted as valid if **at least one** candidate $p$ is legal (not forbidden).
   - **False-Forbidden Recursion Termination**: Recursive calls temporarily place Black stones on the board; upon reaching the safety depth limit (depth 16), they fall back to returning `false` (not forbidden).

---

## 3. I/O Protocol and Time Constraints

- **Turn Order Input**: At startup, send `0` (computer plays first) or `1` (player plays first)
- **Output Format**: `COMP, r, c\n` + immediate `std::flush` (while `COM: r, c` is also recognized in some harnesses, this project standardizes on `COMP, r, c`)
- **Input Format**: Accepts both `PLAYER, r, c` and `PLAYER: r, c` (case-insensitive, allows `\r\n` and whitespace, exception-free integer parsing via `std::from_chars`, rejects trailing garbage)
- **Invalid Input Error Output**: During normal play, `stdout` outputs only moves (`COMP, r, c`) and game-end declarations. Only when invalid input arrives (out of bounds, occupied cell, parse failure), output a single line `ERROR: <reason>\n` + `std::flush` to `stdout` and request re-entry. (Exit cleanly without crashing on EOF.)
- **Per-Turn Time Limit**: **strict 2.0-second limit** (timer starts immediately after reading `stdin`; default hard cutoff `1,650ms`, soft cutoff `900ms`)
- **Debug Output Isolation**: No `stderr` output by default. Only when `--debug` is enabled, emit 1 line of JSON to `stderr`.

---

## 4. Prohibited Approaches

- External LLM API calls are prohibited
- **Implementing or using neural networks (DL/NN/NNUE) or any machine learning (ML) models is strictly prohibited** (no offline-trained weights; only 100% hand-crafted domain heuristic constants)
- **GPU computation is prohibited** (Windows CPU-only)

---

## 5. Open Questions

- [ ] **First-mover color mapping**: Standard Renju defines first mover = Black (subject to forbidden moves). Keep default `firstMoverStone = Black, forbiddenStone = Black` while allowing configuration override if needed.
- [ ] **Coordinate order `(row, col)` vs `(col, row)`**: Standardize on `(row, col)` and verify against protocol examples.
- [ ] **Handling incoming Black forbidden moves**: Default to immediate forfeit loss per Section 2, while verifying whether any external referee expects re-entry instead.
- [ ] **Build method**: Support both single-folder `.cpp` compilation (`g++`/`cl`) and CMake builds with 0 warnings.
