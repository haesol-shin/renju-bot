# Rules and Protocol Specification (RULES)

This document defines the 15x15 standard Renju (RIF) rules, I/O protocol, and execution constraints.

---

## 1. Board and Coordinate System

- Board size: `15 x 15`
- Coordinates: top-left `(0, 0)` to bottom-right `(14, 14)`, indexed as `(row, col)`
- Validity: `0 <= r < 15 && 0 <= c < 15`, placement allowed on `Empty` cells only
- Separation of first mover and forbidden-move stone:
  - Default configuration: `firstMoverStone = Black` (first player = Black), `forbiddenStone = Black` (forbidden moves apply to Black)
  - `RuleConfig` keeps the first-mover color and forbidden-move color independently configurable.

---

## 2. Renju Rules (RIF Standard)

### 2.1 Win Conditions
- **Black**: wins by forming **exact five** consecutive Black stones along any of the 4 axes (horizontal, vertical, main diagonal `\`, anti-diagonal `/`).
- **White**: wins by forming **five or more** consecutive White stones (5, 6, 7, ...) along any of the 4 axes.
- **Exact-Five Priority**: if a Black move completes **exact five** along any axis, it is a **legal win for Black**, even if it simultaneously forms 3-3, 4-4, or an overline (6+) on another axis.

### 2.2 Black Forbidden Moves
White has no forbidden moves. When Black plays on an empty cell `(r, c)`, legality is evaluated in the following order:

1. **Exact-Five Priority Check**: if `(r, c)` completes exact five along any axis, the move is **legal (win)**.
2. **Overline**: if `(r, c)` forms 6 or more consecutive Black stones along any axis, it is **forbidden (`Overline`)**.
3. **Double Four**: if placing Black at `(r, c)` creates **>= 2 valid fours containing `(r, c)`**, it is **forbidden (`DoubleFour`)**.
   - **Per-axis four counting**: along a single axis, let $S$ be the set of empty cells that complete an **exact five (not overline)** containing `(r, c)`:
     - $|S| = 0$: 0 fours
     - $|S| = 1$: **1 four** (closed four or split four)
     - $|S| = 2$ with $p_2 - p_1 = 5$ (i.e., `.BBBB.` with 4 contiguous Black stones between $p_1$ and $p_2$): **1 open four (legal)**
     - Any other $|S| \ge 2$ (e.g., `B.BBB.B`, `BB.BB.BB`, `BBB.B.BBB`, where $p_2 - p_1 \le 4$): **2 fours on the same line -> immediate DoubleFour**
   - Because each completion point $p$ forms exact five on that axis, exact-five priority makes $p$ an immediate win, so no recursive forbidden check on $p$ is required.
4. **Double Three**: if placing Black at `(r, c)` creates **>= 2 valid open threes containing `(r, c)`**, it is **forbidden (`DoubleThree`)**.
   - **Straight Four (Open Four) definition**: 4 contiguous Black stones with empty cells on both ends where playing on either end forms **exact five without overline** (`[!B] . B B B B . [!B]`). A split four is not a straight four.
   - **Valid Open Three definition**: along an axis, there exists an empty cell $p$ such that adding a Black stone at $p$ forms a **straight four** containing `(r, c)` AND **$p$ itself is not a forbidden Black move**.
   - **At most one per axis**: even if two empty cells $p_1, p_2$ on the same axis (such as `. . B B B . .`) both form a straight four, that axis contributes **at most 1 open three**, counted as valid if **at least one** candidate $p$ is legal (not forbidden).
   - **False double-three recursion termination**: recursive checks place temporary Black stones on the board and safely fall back to `false` (not forbidden) if the recursion depth limit (16) is reached.

---

## 3. I/O Protocol and Time Constraints

- **First-player input**: at startup, read `0` (computer plays first) or `1` (player plays first).
- **Output format**: `COMP, r, c\n` followed immediately by `std::flush` (fixed `COMP, r, c` format).
- **Input format**: accepts both `PLAYER, r, c` and `PLAYER: r, c` (case-insensitive, tolerates `\r\n` and whitespace, exception-free `std::from_chars` integer parsing, rejects trailing garbage).
- **Invalid input error handling**: during normal play, `stdout` emits only `COMP, r, c` moves and the game-over line. Only on invalid input (out-of-bounds, occupied cell, parse error), emit a single `ERROR: <reason>\n` + `std::flush` line to `stdout` and request re-entry. Exit cleanly on EOF.
- **Per-move time limit**: **strict 2.0 s** (timer starts immediately after reading `stdin`; default hard cutoff `1,650 ms`, soft cutoff `900 ms`).
- **Debug output isolation**: zero `stderr` output by default. Only when `--debug` is enabled, emit a single-line JSON record per move to `stderr`.

---

## 4. Implementation Constraints

- No external LLM API calls.
- **No neural networks (DL/NN/NNUE) or machine learning (ML) models** (no offline-trained weights; 100% pure search algorithms and hand-crafted domain heuristics).
- **No GPU compute** (Windows CPU-only).
