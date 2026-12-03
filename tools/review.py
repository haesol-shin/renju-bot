"""Deterministic, display-only game review (no learned engine evaluation).

Calibration: python -m tools.review --calibrate tools/out
"""
from __future__ import annotations

import argparse
import json
import math
import os
from pathlib import Path
import subprocess
import threading
import uuid
from collections import Counter, OrderedDict, deque
from dataclasses import dataclass

DEFAULT_SCALE = 2000.0
CALIBRATION_PATH = Path(__file__).with_name("review_calibration.json")
# The desktop launcher has no console. Do not compete at the bot's priority.
WORKER_FLAGS = (getattr(subprocess, "CREATE_NO_WINDOW", 0) |
                getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0))
LABELS = {"best": "최선", "excellent": "좋은 수", "good": "좋은 수", "inaccuracy": "아쉬운 수", "mistake": "실수", "blunder": "큰 실수", "forced_blunder": "큰 실수", "miss": "놓친 승리", "great": "묘수", "book": "정석", "unverified": "판단 보류"}


def score_to_ep(score: float, scale: float = DEFAULT_SCALE) -> float:
    if not math.isfinite(score) or not math.isfinite(scale) or scale <= 0:
        raise ValueError("점수와 양의 스케일이 필요합니다.")
    if abs(score) >= 999000:
        return 1.0 if score > 0 else 0.0
    return 1.0 / (1.0 + math.exp(-max(-700.0, min(700.0, score / scale))))


def classify_loss(loss: float) -> str:
    for boundary, name in [(0, "best"), (.02, "excellent"), (.05, "good"), (.10, "inaccuracy"), (.20, "mistake")]:
        if loss <= boundary + 1e-12:
            return name
    return "blunder"


def accuracy(losses: list[float]) -> float:
    return round(100 * math.exp(-5 * sum(losses) / len(losses)), 1) if losses else 100.0


def review_move(row: dict, scale: float = DEFAULT_SCALE) -> dict:
    before = score_to_ep(row["score_before"], scale)
    if row.get("forced") in ("win", "loss"):
        before = float(row["forced"] == "win")
    is_forbidden = bool(row.get("forbidden"))
    played = score_to_ep(row["score_played"], scale)
    if row.get("played_allows_forced_loss") or is_forbidden:
        played = 0.0
    loss = max(0.0, before - played)
    already_lost = row.get("forced") == "loss" and not row.get("played_missed_forced_win")
    no_alternative = row.get("forced") == "no_alternative"
    if not is_forbidden and not no_alternative and (already_lost or row["played"] == row["best"]):
        loss = 0.0  # a lost position or the engine's own choice cannot lose expected points
        played = before
    kind = classify_loss(loss)
    if row["played"] == row["best"]:
        explanation = "엔진도 같은 자리를 골랐어요"
    elif loss <= .05:
        explanation = "최선수와 거의 차이가 없어요"
    elif loss <= .10:
        explanation = "조금 손해예요. 더 좋은 자리가 있었어요"
    elif loss <= .20:
        explanation = "형세가 눈에 띄게 나빠졌어요"
    else:
        explanation = "형세가 많이 나빠졌어요"
    if already_lost:
        explanation = "이미 상대의 강제승이 성립한 국면"
    if is_forbidden:
        kind, explanation = "forced_blunder", "렌주 금수 반칙패"
    elif no_alternative:
        kind, explanation = "unverified", "확인한 후보에서 상대의 강제승을 피할 수를 찾지 못함"
        loss = None
    elif row.get("played_allows_forced_loss") and not already_lost and row["played"] != row["best"]:
        kind, explanation = "forced_blunder", "이 수 다음에 상대가 막을 수 없는 공격을 시작할 수 있었어요"
    elif row.get("played_missed_forced_win"):
        kind, explanation = "miss", "여기서 바로 이길 수 있었어요"
    elif row.get("book"):
        kind, explanation = "book", "검증된 정석 수순"
    elif row["played"] == row["best"] and len(row.get("top", [])) >= 2 and before - score_to_ep(row["top"][1]["score"], scale) >= .2:
        kind, explanation = "great", "차선수보다 기대 승점이 20% 이상 높은 유일한 최선수"
    return {**row, "ep_before": before, "ep_played": played, "ep_loss": loss,
            "black_ep": played if row["side"] == "B" else 1 - played,
            "classification": kind, "label": LABELS[kind], "explanation": explanation,
            "pv": row.get("pv", [row["best"]])}


def summarize(rows: list[dict]) -> dict:
    return {side: {"accuracy": accuracy([r["ep_loss"] for r in rows if r["side"] == side and r["ep_loss"] is not None]),
                   "counts": dict(Counter(r["classification"] for r in rows if r["side"] == side))}
            for side in ("B", "W")}


def load_scale() -> float:
    if not CALIBRATION_PATH.exists():
        return DEFAULT_SCALE
    scale = float(json.loads(CALIBRATION_PATH.read_text(encoding="utf-8"))["scale"])
    if not math.isfinite(scale) or scale <= 0:
        raise ValueError("복기 보정 스케일이 올바르지 않습니다.")
    return scale


def calibrate(directory: Path, output: Path = CALIBRATION_PATH) -> dict:
    """Choose a display scale by empirical Brier error on completed arena games.

    This changes only the score-to-display mapping, never engine parameters.
    """
    samples = []
    files = sorted(directory.glob("*.jsonl"))
    for path in files:
        for line in path.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            game = json.loads(line)
            winner = game.get("winner_color")
            if winner not in ("BLACK", "WHITE") and game.get("reason") not in ("DRAW", "BOARD_FULL"):
                continue
            for move in game.get("moves", []):
                score = (move.get("metrics") or {}).get("score")
                if isinstance(score, (int, float)) and math.isfinite(score) and abs(score) < 999000:
                    samples.append((score, .5 if winner is None else float(move.get("color") == winner)))
    if not samples:
        raise ValueError("보정 가능한 완료 대국 점수가 없습니다.")
    candidates = [250 * 2 ** (i / 4) for i in range(25)]
    scale = min(candidates, key=lambda s: sum((score_to_ep(x, s) - y) ** 2 for x, y in samples))
    result = {"scale": scale, "samples": len(samples), "files": len(files), "method": "display-only empirical Brier scale grid"}
    output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return result


def validate_moves(moves: object) -> list[list[int]]:
    if not isinstance(moves, list) or not moves:
        raise ValueError("기보는 1~225수여야 합니다.")
    if moves[-1] == [-1, -1] and all(type(x) is int for x in moves[-1]):
        moves = moves[:-1]
    if len(moves) > 225:
        raise ValueError("기보는 1~225수여야 합니다.")
    seen = set()
    for move in moves:
        if not isinstance(move, list) or len(move) != 2 or any(type(x) is not int or not 0 <= x < 15 for x in move):
            raise ValueError("착수 좌표는 0~14 정수 쌍이어야 합니다.")
        if tuple(move) in seen:
            raise ValueError("중복 착수 좌표입니다.")
        seen.add(tuple(move))
    return moves


def available_cores() -> int:
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes

        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.GetCurrentProcess.restype = wintypes.HANDLE
        mask, system_mask = ctypes.c_size_t(), ctypes.c_size_t()
        kernel.GetProcessAffinityMask.argtypes = [
            wintypes.HANDLE, ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_size_t),
        ]
        if kernel.GetProcessAffinityMask(kernel.GetCurrentProcess(), ctypes.byref(mask),
                                         ctypes.byref(system_mask)) and mask.value:
            return mask.value.bit_count()
    elif hasattr(os, "sched_getaffinity"):
        return len(os.sched_getaffinity(0))
    return os.cpu_count() or 1


@dataclass(frozen=True)
class _Request:
    moves: tuple[tuple[int, int], ...]
    build: tuple[int, ...]
    options: tuple[str, ...]
    scale: float

    def key(self, ply: int) -> tuple:
        return self.build, self.options, self.scale, self.moves[:ply + 1]


@dataclass
class _Live:
    request: _Request
    cursor: int = 0


@dataclass(eq=False)
class _Task:
    request: _Request
    first: int
    stop: int
    job: str | None = None
    room: str | None = None
    cancelled: bool = False
    process: subprocess.Popen | None = None


class ReviewJobs:
    """Bounded review processes, a shared prefix cache and ordered poll snapshots."""

    ANALYZE_NODES = 100_000
    ANALYZE_ARGS = ("--analyze", "--analyze-ms", "30000", "--nodes", str(ANALYZE_NODES),
                    "--threads", "1", "--multipv", "3")
    CACHE_ROWS = 1024

    def __init__(self, command: list[str]):
        self.command = tuple(command)
        self.worker_count = max(1, min(available_cores() - 1, 6))
        self.cv = threading.Condition()
        self.jobs: dict[str, dict] = {}
        self.closed = False
        self._workers: list[threading.Thread] = []
        self._job: str | None = None
        self._rows: list[dict | None] = []
        self._foreground: deque[_Task] = deque()
        self._live: OrderedDict[str, _Live] = OrderedDict()
        self._active: set[_Task] = set()
        self._cache: OrderedDict[tuple, dict] = OrderedDict()

    def _engine_build(self) -> tuple[int, ...]:
        build = os.stat(self.command[0])
        # atime can change just by running the executable.
        return build.st_dev, build.st_ino, build.st_size, build.st_mtime_ns, build.st_ctime_ns

    def _request(self, moves: list[list[int]]) -> _Request:
        return _Request(tuple(map(tuple, moves)), self._engine_build(), self.ANALYZE_ARGS, load_scale())

    def _cached(self, key: tuple) -> dict | None:
        row = self._cache.get(key)
        if row is not None:
            self._cache.move_to_end(key)
        return row

    def _wake(self) -> None:
        if not self._workers:
            for i in range(self.worker_count):
                worker = threading.Thread(target=self._work, name=f"review-{i + 1}", daemon=True)
                self._workers.append(worker)
                worker.start()
        self.cv.notify_all()

    def start(self, moves: object) -> dict:
        moves = validate_moves(moves)
        with self.cv:
            if self.closed or self._job is not None:
                raise RuntimeError("다른 복기가 진행 중입니다.")
            while len(self.jobs) >= 16:
                del self.jobs[next(iter(self.jobs))]
            ident = uuid.uuid4().hex
            job = {"id": ident, "status": "running", "completed": 0, "total": len(moves),
                   "progress": 0, "moves": [], "summary": {}}
            self.jobs[ident] = job
            self._job = ident
            self._rows = []
            try:
                if moves:
                    request = self._request(moves)
                    self._rows = [self._cached(request.key(i)) for i in range(len(moves))]
                    # Several chunks per worker balance tactical plies of unequal cost.
                    chunk = max(1, math.ceil(self._rows.count(None) / (2 * self.worker_count)))
                    i = 0
                    while i < len(moves):
                        if self._rows[i] is not None:
                            i += 1
                            continue
                        stop = i + 1
                        while stop < len(moves) and stop - i < chunk and self._rows[stop] is None:
                            stop += 1
                        self._foreground.append(_Task(request, i, stop, job=ident))
                        i = stop
                self._publish()
            except (OSError, ValueError) as exc:
                self._fail(exc)
            if self._foreground:
                # Foreground review gets every slot; completed live rows stay cached.
                for task in self._active:
                    if task.room is not None:
                        self._cancel(task)
                self._wake()
            return json.loads(json.dumps(job))

    def get(self, ident: str) -> dict | None:
        with self.cv:
            job = self.jobs.get(ident)
            return json.loads(json.dumps(job)) if job else None

    def preanalyze(self, room: str, moves: list[list[int]]) -> None:
        if not moves:
            return
        try:
            request = self._request(validate_moves(moves))
        except (OSError, ValueError):
            # A missing or unusable review engine must not affect play.
            return
        with self.cv:
            if self.closed:
                return
            previous = self._live.get(room)
            cursor = 0
            if previous and previous.cursor and request.key(previous.cursor - 1) == previous.request.key(previous.cursor - 1):
                cursor = previous.cursor
            self._live[room] = _Live(request, cursor)
            self._wake()

    def cancel_live(self, room: str) -> None:
        with self.cv:
            self._live.pop(room, None)
            for task in self._active:
                if task.room == room:
                    self._cancel(task)

    @staticmethod
    def _cancel(task: _Task) -> None:
        task.cancelled = True
        if task.process is not None and task.process.poll() is None:
            task.process.kill()

    def _next(self) -> _Task | None:
        if self._foreground:
            return self._foreground.popleft()
        if self._job is not None:
            return None
        busy_rooms = {task.room for task in self._active}
        for room in tuple(self._live):
            if room in busy_rooms:
                continue
            live = self._live[room]
            request = live.request
            for i in range(live.cursor, len(request.moves)):
                if request.key(i) not in self._cache:
                    live.cursor = i
                    self._live.move_to_end(room)
                    stop = min(i + 2, len(request.moves))
                    if stop > i + 1 and request.key(i + 1) in self._cache:
                        stop -= 1
                    return _Task(request, i, stop, room=room)
            del self._live[room]
        return None

    def _publish(self) -> None:
        job = self.jobs[self._job]
        prefix = job["moves"]
        while len(prefix) < len(self._rows) and (row := self._rows[len(prefix)]) is not None:
            prefix.append(row)
        done = len(prefix)
        job.update(completed=done, progress=round(done / len(self._rows), 3) if self._rows else 1)
        if done == len(self._rows):
            job.update(status="done", summary=summarize(prefix))
            self._job = None
            self._rows = []

    def _fail(self, exc: Exception) -> None:
        self.jobs[self._job].update(status="error", error=str(exc))
        for task in self._active:
            if task.job == self._job:
                self._cancel(task)
        self._job = None
        self._rows = []
        self._foreground.clear()

    def _work(self) -> None:
        while True:
            with self.cv:
                while not self.closed and (task := self._next()) is None:
                    self.cv.wait()
                if self.closed:
                    return
                self._active.add(task)
            try:
                rows = self._analyze(task)
                with self.cv:
                    if not task.cancelled:
                        for i, row in enumerate(rows, task.first):
                            key = task.request.key(i)
                            self._cache[key] = row
                            self._cache.move_to_end(key)
                            if len(self._cache) > self.CACHE_ROWS:
                                self._cache.popitem(last=False)
                            if task.job is not None:
                                self._rows[i] = row
                        if task.job is not None:
                            self._publish()
                        elif (live := self._live.get(task.room)) and (
                                live.request.key(task.stop - 1) == task.request.key(task.stop - 1)):
                            live.cursor = task.stop
            except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as exc:
                with self.cv:
                    if not task.cancelled:
                        if task.job is not None:
                            self._fail(exc)
                        elif (live := self._live.get(task.room)) and live.request is task.request:
                            del self._live[task.room]
            finally:
                with self.cv:
                    self._active.remove(task)
                    self.cv.notify_all()

    def _analyze(self, task: _Task) -> list[dict]:
        request = task.request
        command = [*self.command, *request.options, "--analyze-from", str(task.first)]
        if os.name == "posix":
            command = ["nice", "-n", "5", *command]
        with self.cv:
            if task.cancelled:
                return []
            proc = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                    stderr=subprocess.DEVNULL, text=True, encoding="utf-8",
                                    creationflags=WORKER_FLAGS)
            task.process = proc
        try:
            payload = json.dumps({"moves": request.moves[:task.stop]}) + "\n"
            output, _ = proc.communicate(payload, timeout=30 + (task.stop - task.first) * 5)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.communicate()
        lines = output.splitlines()
        if proc.returncode or len(lines) != task.stop - task.first + 1 or json.loads(lines[-1]) != {"done": True}:
            raise ValueError("분석기가 완료되지 않았습니다.")
        rows = []
        for i, line in enumerate(lines[:-1], task.first):
            row = json.loads(line)
            if (not isinstance(row, dict) or row.get("ply") != i or
                    row.get("side") != ("B" if i % 2 == 0 else "W") or row.get("played") != list(request.moves[i])):
                raise ValueError("분석기 수순이 기보와 일치하지 않습니다.")
            rows.append(review_move(row, request.scale))
        if self._engine_build() != request.build:
            raise ValueError("복기 중에 분석기가 변경되었습니다.")
        return rows

    def shutdown(self) -> None:
        with self.cv:
            self.closed = True
            if self._job is not None:
                self._fail(RuntimeError("서버가 종료되었습니다."))
            self._live.clear()
            for task in self._active:
                self._cancel(task)
            self.cv.notify_all()
        for worker in self._workers:
            worker.join()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--calibrate", type=Path, required=True)
    print(json.dumps(calibrate(parser.parse_args().calibrate), ensure_ascii=False))
