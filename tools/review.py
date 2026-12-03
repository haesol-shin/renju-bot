"""Deterministic, display-only game review (no learned engine evaluation).

Calibration: python -m tools.review --calibrate tools/out
"""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
import subprocess
import threading
import uuid
from collections import Counter

DEFAULT_SCALE = 2000.0
CALIBRATION_PATH = Path(__file__).with_name("review_calibration.json")
# The desktop launcher has no console; keep the analyzer from opening one.
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)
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
    if not isinstance(moves, list) or not 1 <= len(moves) <= 225:
        raise ValueError("기보는 1~225수여야 합니다.")
    seen = set()
    for move in moves:
        if not isinstance(move, list) or len(move) != 2 or any(type(x) is not int or not 0 <= x < 15 for x in move):
            raise ValueError("착수 좌표는 0~14 정수 쌍이어야 합니다.")
        if tuple(move) in seen:
            raise ValueError("중복 착수 좌표입니다.")
        seen.add(tuple(move))
    return moves


class ReviewJobs:
    """One bounded analysis subprocess, with immutable polling snapshots."""
    def __init__(self, command: list[str]):
        self.command = command
        self.lock = threading.Lock()
        self.jobs: dict[str, dict] = {}
        self.process: subprocess.Popen | None = None
        self.closed = False

    # Fixed node budget, one thread: the same game always yields the same review.
    # 100k nodes keeps a 40-move review near 25 s on the dev machine.
    ANALYZE_NODES = 100_000
    ANALYZE_ARGS = ("--analyze", "--analyze-ms", "30000", "--nodes", str(ANALYZE_NODES), "--threads", "1", "--multipv", "3")

    def start(self, moves: object) -> dict:
        moves = validate_moves(moves)
        with self.lock:
            if self.closed or any(j["status"] == "running" for j in self.jobs.values()):
                raise RuntimeError("다른 복기가 진행 중입니다.")
            while len(self.jobs) >= 16:
                del self.jobs[next(iter(self.jobs))]
            ident = uuid.uuid4().hex
            job = {"id": ident, "status": "running", "completed": 0, "total": len(moves), "progress": 0, "moves": [], "summary": {}}
            self.jobs[ident] = job
        threading.Thread(target=self._run, args=(ident, moves), daemon=True).start()
        return self.get(ident)

    def get(self, ident: str) -> dict | None:
        with self.lock:
            job = self.jobs.get(ident)
            return json.loads(json.dumps(job)) if job else None

    def _run(self, ident: str, moves: list) -> None:
        proc = None
        timer = None
        try:
            scale = load_scale()
            with self.lock:
                if self.closed:
                    raise RuntimeError("서버가 종료되었습니다.")
                proc = subprocess.Popen([*self.command, *self.ANALYZE_ARGS], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, encoding="utf-8", creationflags=NO_WINDOW)
                self.process = proc
            timeout_s = max(60.0, 30.0 + len(moves) * 5.0)
            timer = threading.Timer(timeout_s, proc.kill)
            timer.daemon = True
            timer.start()
            proc.stdin.write(json.dumps({"moves": moves}) + "\n")
            proc.stdin.close()
            rows = []
            done = False
            for line in proc.stdout:
                row = json.loads(line)
                if row.get("done") is True:
                    done = True
                    break
                index = len(rows)
                if index >= len(moves) or row.get("ply") != index or row.get("side") != ("B" if index % 2 == 0 else "W") or row.get("played") != moves[index]:
                    raise ValueError("분석기 수순이 기보와 일치하지 않습니다.")
                rows.append(review_move(row, scale))
                with self.lock:
                    self.jobs[ident].update(moves=list(rows), completed=len(rows), progress=round(len(rows) / len(moves), 3))
            if not done or len(rows) != len(moves) or proc.wait(timeout=3) != 0:
                raise ValueError("분석기가 완료되지 않았습니다.")
            with self.lock:
                self.jobs[ident].update(status="done", summary=summarize(rows))
        except (OSError, ValueError, KeyError, TypeError, RuntimeError, subprocess.SubprocessError) as exc:
            with self.lock:
                self.jobs[ident].update(status="error", error=str(exc))
        finally:
            if timer:
                timer.cancel()
            if proc:
                if proc.poll() is None:
                    proc.kill()
                proc.wait()
                proc.stdout.close()
                if not proc.stdin.closed:
                    proc.stdin.close()
            with self.lock:
                if self.process is proc:
                    self.process = None

    def shutdown(self) -> None:
        with self.lock:
            self.closed = True
            if self.process and self.process.poll() is None:
                self.process.kill()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--calibrate", type=Path, required=True)
    print(json.dumps(calibrate(parser.parse_args().calibrate), ensure_ascii=False))
