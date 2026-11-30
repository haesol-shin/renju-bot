"""RIF Standard 15x15 Renju Referee.

Pure Python 3.12 standard-library implementation matching docs/spec/spec.md (§3.2 & §3.3)
and docs/spec/rules.md (§2). Reusable by both CLI arena (tools/arena.py) and Phase 5 Web UI.
"""

from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum, StrEnum
from typing import Iterable, Optional, Sequence

BOARD_SIZE: int = 15
MAX_FORBIDDEN_RECURSION_DEPTH: int = 16

# Four canonical axes: horizontal, vertical, main diagonal (\), anti-diagonal (/)
DIRECTIONS: tuple[tuple[int, int], ...] = (
    (0, 1),
    (1, 0),
    (1, 1),
    (1, -1),
)


class Stone(IntEnum):
    EMPTY = 0
    BLACK = 1
    WHITE = 2

    def opponent(self) -> Stone:
        if self == Stone.BLACK:
            return Stone.WHITE
        if self == Stone.WHITE:
            return Stone.BLACK
        return Stone.EMPTY

    @property
    def label(self) -> str:
        if self == Stone.BLACK:
            return "BLACK"
        if self == Stone.WHITE:
            return "WHITE"
        return "EMPTY"


class ForbiddenType(StrEnum):
    NONE = "NONE"
    OVERLINE = "OVERLINE"
    DOUBLE_FOUR = "DOUBLE_FOUR"
    DOUBLE_THREE = "DOUBLE_THREE"


class MoveOutcome(StrEnum):
    ONGOING = "ONGOING"
    BLACK_WIN = "BLACK_WIN"
    WHITE_WIN = "WHITE_WIN"
    DRAW = "DRAW"
    FORBIDDEN_BLACK = "FORBIDDEN_BLACK"
    INVALID_MOVE = "INVALID_MOVE"


@dataclass(frozen=True)
class MoveResult:
    outcome: MoveOutcome
    winner: Optional[Stone] = None
    forbidden_type: ForbiddenType = ForbiddenType.NONE
    reason: str = ""


@dataclass(frozen=True)
class Opening:
    """A 3-move RIF Renju opening starting at Tengen (7, 7)."""

    name: str
    moves: tuple[tuple[int, int], tuple[int, int], tuple[int, int]]

    def to_cli_arg(self) -> str:
        return ";".join(f"{r},{c}" for r, c in self.moves)


OpeningSpec = Opening


# 10 curated, distinct, balanced 3-move Renju openings (5 Direct + 5 Indirect).
# Move 1 = Black (7, 7); Move 2 = White (6, 7) [Direct] or (6, 8) [Indirect]; Move 3 = Black.
OPENING_SUITE_10: tuple[Opening, ...] = (
    # Direct openings (Move 2 orthogonally adjacent at (6, 7))
    Opening("D1-Hwawol", ((7, 7), (6, 7), (6, 8))),
    Opening("D2-Powol", ((7, 7), (6, 7), (7, 8))),
    Opening("D3-Unwol", ((7, 7), (6, 7), (8, 8))),
    Opening("D4-Uwol", ((7, 7), (6, 7), (8, 9))),
    Opening("D5-Sinwol", ((7, 7), (6, 7), (7, 9))),
    # Indirect openings (Move 2 diagonally adjacent at (6, 8))
    Opening("I1-Indirect-Adj", ((7, 7), (6, 8), (6, 7))),
    Opening("I2-Indirect-Diag", ((7, 7), (6, 8), (6, 6))),
    Opening("I3-Indirect-Knight", ((7, 7), (6, 8), (5, 7))),
    Opening("I4-Indirect-Opp", ((7, 7), (6, 8), (8, 6))),
    Opening("I5-Indirect-Wide", ((7, 7), (6, 8), (7, 5))),
)


# All 26 official RIF standard 3-move openings (13 Direct + 13 Indirect).
# - Direct (D1..D13): Move 1 = (7, 7), Move 2 = (6, 7), Move 3 at all 13 canonical
#   cells in the 5x5 central box [5..9] x [7..9] (modulo reflection across col=7).
# - Indirect (I1..I13): Move 1 = (7, 7), Move 2 = (6, 6), Move 3 at all 13 canonical
#   cells in the 5x5 central box with 5 <= r <= c <= 9 (modulo reflection across r=c).
OPENING_SUITE_26: tuple[OpeningSpec, ...] = (
    # 13 Direct openings
    Opening("D1-Chosei", ((7, 7), (6, 7), (5, 7))),
    Opening("D2-Kyogetsu", ((7, 7), (6, 7), (5, 8))),
    Opening("D3-Kosei", ((7, 7), (6, 7), (5, 9))),
    Opening("D4-Suigetsu", ((7, 7), (6, 7), (6, 8))),
    Opening("D5-Ryusei", ((7, 7), (6, 7), (6, 9))),
    Opening("D6-Ungetsu", ((7, 7), (6, 7), (7, 8))),
    Opening("D7-Ugetsu", ((7, 7), (6, 7), (7, 9))),
    Opening("D8-Zangetsu", ((7, 7), (6, 7), (8, 7))),
    Opening("D9-Kagetsu", ((7, 7), (6, 7), (8, 8))),
    Opening("D10-Hogetsu", ((7, 7), (6, 7), (8, 9))),
    Opening("D11-Kangetsu", ((7, 7), (6, 7), (9, 7))),
    Opening("D12-Keigetsu", ((7, 7), (6, 7), (9, 8))),
    Opening("D13-Shingetsu", ((7, 7), (6, 7), (9, 9))),
    # 13 Indirect openings
    Opening("I1-Suisei", ((7, 7), (6, 6), (5, 5))),
    Opening("I2-Rangetsu", ((7, 7), (6, 6), (5, 6))),
    Opening("I3-Shogetsu", ((7, 7), (6, 6), (5, 7))),
    Opening("I4-Meigetsu", ((7, 7), (6, 6), (5, 8))),
    Opening("I5-Yusei", ((7, 7), (6, 6), (5, 9))),
    Opening("I6-Kogetsu", ((7, 7), (6, 6), (6, 7))),
    Opening("I7-Shagetsu", ((7, 7), (6, 6), (6, 8))),
    Opening("I8-Myojo", ((7, 7), (6, 6), (6, 9))),
    Opening("I9-Sogetsu", ((7, 7), (6, 6), (7, 8))),
    Opening("I10-Gyogetsu", ((7, 7), (6, 6), (7, 9))),
    Opening("I11-Ginsei", ((7, 7), (6, 6), (8, 8))),
    Opening("I12-Sangetsu", ((7, 7), (6, 6), (8, 9))),
    Opening("I13-Sosei", ((7, 7), (6, 6), (9, 9))),
)


def parse_opening_arg(spec: str) -> list[tuple[int, int]]:
    """Parse an opening string like '7,7;6,7;6,8' into [(r, c), ...]."""
    text = spec.strip()
    if not text:
        return []
    moves: list[tuple[int, int]] = []
    for part in text.split(";"):
        part = part.strip()
        if not part:
            continue
        coords = part.split(",")
        if len(coords) != 2:
            raise ValueError(f"Invalid opening coordinate: {part!r}")
        r = int(coords[0].strip())
        c = int(coords[1].strip())
        if not in_bounds(r, c):
            raise ValueError(f"Opening coordinate out of bounds: ({r}, {c})")
        moves.append((r, c))
    return moves


def in_bounds(r: int, c: int) -> bool:
    return 0 <= r < BOARD_SIZE and 0 <= c < BOARD_SIZE


def _extract_grid(board: RenjuBoard | Sequence[Sequence[int]]) -> list[list[int]]:
    if isinstance(board, RenjuBoard):
        return board.grid
    return [list(row) for row in board]


def count_contiguous(
    grid: Sequence[Sequence[int]],
    r: int,
    c: int,
    dr: int,
    dc: int,
    stone: int,
) -> int:
    """Count contiguous stones of color `stone` through (r, c) along (dr, dc).

    Assumes grid[r][c] == stone.
    """
    if not in_bounds(r, c) or grid[r][c] != stone:
        return 0
    total = 1
    nr, nc = r + dr, c + dc
    while 0 <= nr < BOARD_SIZE and 0 <= nc < BOARD_SIZE and grid[nr][nc] == stone:
        total += 1
        nr += dr
        nc += dc
    nr, nc = r - dr, c - dc
    while 0 <= nr < BOARD_SIZE and 0 <= nc < BOARD_SIZE and grid[nr][nc] == stone:
        total += 1
        nr -= dr
        nc -= dc
    return total


def is_five_exact(grid: Sequence[Sequence[int]], r: int, c: int, stone: int) -> bool:
    """Return True if (r, c) completes an exact 5-in-a-row in at least one axis."""
    if not in_bounds(r, c) or grid[r][c] != stone:
        return False
    for dr, dc in DIRECTIONS:
        if count_contiguous(grid, r, c, dr, dc, stone) == 5:
            return True
    return False


def is_five_or_more(grid: Sequence[Sequence[int]], r: int, c: int, stone: int) -> bool:
    """Return True if (r, c) completes 5 or more in a row in at least one axis."""
    if not in_bounds(r, c) or grid[r][c] != stone:
        return False
    for dr, dc in DIRECTIONS:
        if count_contiguous(grid, r, c, dr, dc, stone) >= 5:
            return True
    return False


def is_overline(grid: Sequence[Sequence[int]], r: int, c: int, stone: int) -> bool:
    """Return True if (r, c) completes 6 or more in a row in at least one axis."""
    if not in_bounds(r, c) or grid[r][c] != stone:
        return False
    for dr, dc in DIRECTIONS:
        if count_contiguous(grid, r, c, dr, dc, stone) >= 6:
            return True
    return False


def check_win(
    board: RenjuBoard | Sequence[Sequence[int]],
    r: int,
    c: int,
    stone: Stone,
) -> bool:
    """Check whether `stone` placed at (r, c) wins under RIF Renju rules."""
    grid = board.grid if isinstance(board, RenjuBoard) else board
    if stone == Stone.BLACK:
        return is_five_exact(grid, r, c, Stone.BLACK)
    if stone == Stone.WHITE:
        return is_five_or_more(grid, r, c, Stone.WHITE)
    return False


def _is_straight_four_in_dir(
    grid: list[list[int]],
    r: int,
    c: int,
    dr: int,
    dc: int,
    required_offset: Optional[int] = None,
) -> bool:
    """Check if (r, c) lies in a strict Straight Four [!B].BBBB.[!B] along (dr, dc).

    Assumes grid[r][c] == Stone.BLACK. If `required_offset` is provided, also requires
    that the cell at offset `required_offset` from (r, c) belongs to the 4-stone run.
    """
    neg = 0
    while True:
        nr = r - (neg + 1) * dr
        nc = c - (neg + 1) * dc
        if in_bounds(nr, nc) and grid[nr][nc] == Stone.BLACK:
            neg += 1
        else:
            break

    pos = 0
    while True:
        nr = r + (pos + 1) * dr
        nc = c + (pos + 1) * dc
        if in_bounds(nr, nc) and grid[nr][nc] == Stone.BLACK:
            pos += 1
        else:
            break

    # Must be exactly 4 contiguous Black stones
    if neg + pos + 1 != 4:
        return False

    # The newly added stone p (at required_offset) must actually be part of the 4-stone run
    if required_offset is not None and not (-neg <= required_offset <= pos):
        return False

    # Immediately adjacent endpoints must exist and be EMPTY
    left1_r, left1_c = r - (neg + 1) * dr, c - (neg + 1) * dc
    right1_r, right1_c = r + (pos + 1) * dr, c + (pos + 1) * dc
    if not (in_bounds(left1_r, left1_c) and grid[left1_r][left1_c] == Stone.EMPTY):
        return False
    if not (in_bounds(right1_r, right1_c) and grid[right1_r][right1_c] == Stone.EMPTY):
        return False

    # Outer cells beyond both empty endpoints must NOT be BLACK (else placing there is overline)
    left2_r, left2_c = r - (neg + 2) * dr, c - (neg + 2) * dc
    if in_bounds(left2_r, left2_c) and grid[left2_r][left2_c] == Stone.BLACK:
        return False

    right2_r, right2_c = r + (pos + 2) * dr, c + (pos + 2) * dc
    if in_bounds(right2_r, right2_c) and grid[right2_r][right2_c] == Stone.BLACK:
        return False

    return True


def _count_fours_in_dir(
    grid: list[list[int]],
    r: int,
    c: int,
    dr: int,
    dc: int,
) -> int:
    """Count valid Black fours containing (r, c) along a single axis (dr, dc).

    Follows spec.md §3.3 item 3:
    Collect empty offsets S (in [-4..4]) completing exact 5 containing (r, c):
      - |S| == 0 -> 0
      - |S| == 1 -> 1
      - |S| == 2 and S[1] - S[0] == 5 -> 1 (single open four .BBBB., legal!)
      - any other |S| >= 2 -> 2 (double four on same line -> forbidden)
    """
    completing_offsets: list[int] = []
    for k in range(-4, 5):
        if k == 0:
            continue
        pr, pc = r + k * dr, c + k * dc
        if not in_bounds(pr, pc) or grid[pr][pc] != Stone.EMPTY:
            continue
        grid[pr][pc] = Stone.BLACK
        try:
            if count_contiguous(grid, r, c, dr, dc, Stone.BLACK) == 5:
                completing_offsets.append(k)
        finally:
            grid[pr][pc] = Stone.EMPTY

    n = len(completing_offsets)
    if n == 0:
        return 0
    if n == 1:
        return 1
    if n == 2 and (completing_offsets[1] - completing_offsets[0] == 5):
        return 1
    return 2


def _has_valid_open_three_in_dir(
    grid: list[list[int]],
    r: int,
    c: int,
    dr: int,
    dc: int,
    depth: int,
) -> bool:
    """Return True if there is a valid Open Three containing (r, c) along (dr, dc).

    Follows spec.md §3.3 item 4:
    At most 1 open three per axis; returns True as soon as at least one empty cell p
    in [-3..3] forms a strict Straight Four containing (r, c) AND p itself is not forbidden.
    """
    for k in range(-3, 4):
        if k == 0:
            continue
        pr, pc = r + k * dr, c + k * dc
        if not in_bounds(pr, pc) or grid[pr][pc] != Stone.EMPTY:
            continue

        grid[pr][pc] = Stone.BLACK
        try:
            forms_straight_four = _is_straight_four_in_dir(
                grid, r, c, dr, dc, required_offset=k
            )
        finally:
            grid[pr][pc] = Stone.EMPTY

        if forms_straight_four:
            # Recursive false-forbidden check on p (with (r, c) still placed, p empty).
            # Match C++ RenjuRuleChecker::hasValidOpenThreeOnLine: at depth >= 16,
            # skip only the recursive double-three sub-check while still evaluating
            # exact-5 / overline / double-four at depth == 16.
            if depth >= MAX_FORBIDDEN_RECURSION_DEPTH:
                return True
            if _check_forbidden_grid(grid, pr, pc, depth + 1) == ForbiddenType.NONE:
                return True

    return False


def _check_forbidden_grid(
    grid: list[list[int]],
    r: int,
    c: int,
    depth: int = 0,
) -> ForbiddenType:
    """Core RIF Black forbidden-point check on a mutable 15x15 grid."""
    if not in_bounds(r, c) or grid[r][c] != Stone.EMPTY:
        return ForbiddenType.NONE

    grid[r][c] = Stone.BLACK
    try:
        # 1. Exact-5 priority: wins even if another axis has overline, 4-4, or 3-3.
        if is_five_exact(grid, r, c, Stone.BLACK):
            return ForbiddenType.NONE

        # 2. Overline (>= 6 contiguous Black stones)
        if is_overline(grid, r, c, Stone.BLACK):
            return ForbiddenType.OVERLINE

        # 3. Double Four (>= 2 valid fours containing (r, c))
        four_count = 0
        for dr, dc in DIRECTIONS:
            four_count += _count_fours_in_dir(grid, r, c, dr, dc)
            if four_count >= 2:
                return ForbiddenType.DOUBLE_FOUR

        # 4. Double Three (>= 2 valid open threes containing (r, c))
        open_three_count = 0
        for dr, dc in DIRECTIONS:
            if _has_valid_open_three_in_dir(grid, r, c, dr, dc, depth):
                open_three_count += 1
                if open_three_count >= 2:
                    return ForbiddenType.DOUBLE_THREE

        return ForbiddenType.NONE
    finally:
        grid[r][c] = Stone.EMPTY


def check_forbidden(
    board: RenjuBoard | Sequence[Sequence[int]],
    r: int,
    c: int,
    depth: int = 0,
) -> ForbiddenType:
    """Check whether placing a Black stone at empty cell (r, c) is RIF-forbidden."""
    grid = board.grid if isinstance(board, RenjuBoard) else _extract_grid(board)
    return _check_forbidden_grid(grid, r, c, depth)


def is_forbidden(
    board: RenjuBoard | Sequence[Sequence[int]],
    r: int,
    c: int,
) -> bool:
    """Return True if (r, c) is a forbidden point for Black."""
    return check_forbidden(board, r, c) != ForbiddenType.NONE


def list_forbidden_points(
    board: RenjuBoard | Sequence[Sequence[int]],
) -> list[tuple[int, int]]:
    """Return all currently forbidden (r, c) points for Black on the board."""
    grid = board.grid if isinstance(board, RenjuBoard) else _extract_grid(board)
    points: list[tuple[int, int]] = []
    for r in range(BOARD_SIZE):
        for c in range(BOARD_SIZE):
            if grid[r][c] == Stone.EMPTY:
                if _check_forbidden_grid(grid, r, c, 0) != ForbiddenType.NONE:
                    points.append((r, c))
    return points


def list_forbidden_map(
    board: RenjuBoard | Sequence[Sequence[int]],
) -> dict[tuple[int, int], ForbiddenType]:
    """Return a dict mapping each forbidden (r, c) for Black to its ForbiddenType."""
    grid = board.grid if isinstance(board, RenjuBoard) else _extract_grid(board)
    result: dict[tuple[int, int], ForbiddenType] = {}
    for r in range(BOARD_SIZE):
        for c in range(BOARD_SIZE):
            if grid[r][c] == Stone.EMPTY:
                ftype = _check_forbidden_grid(grid, r, c, 0)
                if ftype != ForbiddenType.NONE:
                    result[(r, c)] = ftype
    return result


class RenjuBoard:
    """15x15 RIF Renju board with move history, win detection, and forbidden rules."""

    def __init__(self) -> None:
        self.grid: list[list[int]] = [
            [int(Stone.EMPTY)] * BOARD_SIZE for _ in range(BOARD_SIZE)
        ]
        self.moves: list[tuple[int, int, Stone]] = []
        self.next_stone: Stone = Stone.BLACK

    def copy(self) -> RenjuBoard:
        cloned = RenjuBoard()
        cloned.grid = [row[:] for row in self.grid]
        cloned.moves = list(self.moves)
        cloned.next_stone = self.next_stone
        return cloned

    def get(self, r: int, c: int) -> Stone:
        return Stone(self.grid[r][c])

    def is_empty(self, r: int, c: int) -> bool:
        return in_bounds(r, c) and self.grid[r][c] == Stone.EMPTY

    def stone_count(self) -> int:
        return sum(
            1
            for r in range(BOARD_SIZE)
            for c in range(BOARD_SIZE)
            if self.grid[r][c] != Stone.EMPTY
        )

    def place_raw(self, r: int, c: int, stone: Stone) -> None:
        """Directly set a cell without turn or rule checks (useful for test setups)."""
        if not in_bounds(r, c):
            raise ValueError(f"Out of bounds: ({r}, {c})")
        self.grid[r][c] = int(stone)

    def remove_raw(self, r: int, c: int) -> None:
        if not in_bounds(r, c):
            raise ValueError(f"Out of bounds: ({r}, {c})")
        self.grid[r][c] = int(Stone.EMPTY)

    def check_forbidden(self, r: int, c: int) -> ForbiddenType:
        return _check_forbidden_grid(self.grid, r, c, 0)

    def is_forbidden(self, r: int, c: int) -> bool:
        return self.check_forbidden(r, c) != ForbiddenType.NONE

    def list_forbidden_points(self) -> list[tuple[int, int]]:
        return list_forbidden_points(self)

    def list_forbidden_map(self) -> dict[tuple[int, int], ForbiddenType]:
        return list_forbidden_map(self)

    def play(self, r: int, c: int, stone: Optional[Stone] = None) -> MoveResult:
        """Apply a move with full RIF Renju validation and win/draw detection."""
        mover = self.next_stone if stone is None else stone
        if mover not in (Stone.BLACK, Stone.WHITE):
            return MoveResult(
                outcome=MoveOutcome.INVALID_MOVE,
                winner=None,
                reason=f"Invalid stone: {mover}",
            )

        if not in_bounds(r, c):
            return MoveResult(
                outcome=MoveOutcome.INVALID_MOVE,
                winner=mover.opponent(),
                reason=f"Out of bounds move: ({r}, {c})",
            )

        if self.grid[r][c] != Stone.EMPTY:
            return MoveResult(
                outcome=MoveOutcome.INVALID_MOVE,
                winner=mover.opponent(),
                reason=f"Cell already occupied: ({r}, {c})",
            )

        if mover == Stone.BLACK:
            ftype = _check_forbidden_grid(self.grid, r, c, 0)
            if ftype != ForbiddenType.NONE:
                return MoveResult(
                    outcome=MoveOutcome.FORBIDDEN_BLACK,
                    winner=Stone.WHITE,
                    forbidden_type=ftype,
                    reason=f"WHITE WIN (BLACK FORBIDDEN: {ftype.value})",
                )

        self.grid[r][c] = int(mover)
        self.moves.append((r, c, mover))
        self.next_stone = mover.opponent()

        if check_win(self, r, c, mover):
            outcome = (
                MoveOutcome.BLACK_WIN if mover == Stone.BLACK else MoveOutcome.WHITE_WIN
            )
            return MoveResult(
                outcome=outcome,
                winner=mover,
                reason=f"{mover.label} WIN",
            )

        if self.stone_count() >= BOARD_SIZE * BOARD_SIZE:
            return MoveResult(
                outcome=MoveOutcome.DRAW,
                winner=None,
                reason="DRAW",
            )

        return MoveResult(outcome=MoveOutcome.ONGOING)

    def apply_opening(self, moves: Iterable[tuple[int, int]]) -> None:
        """Apply a sequence of opening moves starting from Black."""
        for r, c in moves:
            res = self.play(r, c)
            if res.outcome != MoveOutcome.ONGOING:
                raise ValueError(
                    f"Opening move ({r}, {c}) did not leave game ongoing: {res}"
                )

    def undo(self) -> Optional[tuple[int, int, Stone]]:
        """Undo the last move played via play()."""
        if not self.moves:
            return None
        r, c, stone = self.moves.pop()
        self.grid[r][c] = int(Stone.EMPTY)
        self.next_stone = stone
        return (r, c, stone)

    def to_ascii(self, show_forbidden: bool = False) -> str:
        """Render a compact ASCII view of the 15x15 board."""
        forbidden = set(self.list_forbidden_points()) if show_forbidden else set()
        header = "   " + " ".join(f"{c:2d}" for c in range(BOARD_SIZE))
        lines = [header]
        for r in range(BOARD_SIZE):
            cells: list[str] = []
            for c in range(BOARD_SIZE):
                v = self.grid[r][c]
                if v == Stone.BLACK:
                    cells.append(" X")
                elif v == Stone.WHITE:
                    cells.append(" O")
                elif (r, c) in forbidden:
                    cells.append(" !")
                else:
                    cells.append(" .")
            lines.append(f"{r:2d} " + " ".join(cells))
        return "\n".join(lines)
