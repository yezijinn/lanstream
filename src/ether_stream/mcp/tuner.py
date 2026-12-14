"""Closed-loop tuner for the AIM control settings.

Scores a parameter set by replaying the phone's control law against two
synthetic plants: a step target and a sinusoidal tracking target. The
search is a small random sample plus coordinate refinement, so it finishes
in seconds and can be re-run after every model change.

Usage (from E:/opencode/LanStream):
    set PYTHONPATH=src
    python -m ether_stream.mcp.tuner --host 192.168.1.34 --dry-run
    python -m ether_stream.mcp.tuner --host 192.168.1.34 --apply
    python -m ether_stream.mcp.tuner --revert tune-backup.json
"""
from __future__ import annotations

import argparse
import json
import math
import random
import time
from pathlib import Path

from .client import Client
from .controller import Detection, Simulator

FPS = 120.0
DT = 1.0 / FPS
PLANT_GAIN = 0.92
KEYS = ("sens", "kp", "ki", "kd", "ramp")
SPACE = {
    "sens": (0.45, 2.4),
    "kp": (0.18, 1.25),
    "ki": (0.0, 0.06),
    "kd": (0.0, 0.09),
    "ramp": (0.0, 0.32),
}


def _detection(offset_x: float, offset_y: float) -> Detection:
    return Detection(320.0 + offset_x, 320.0 + offset_y, 64.0, 120.0)


def _step(settings: dict) -> dict:
    sim = Simulator(settings)
    offset_x, offset_y = 120.0, 40.0
    outputs = []
    errors = []
    settle = None
    peak = 0.0
    for index in range(150):
        now = index * DT
        mx, my = sim.step(_detection(offset_x, offset_y), now, DT)
        outputs.append((mx, my))
        offset_x -= mx * PLANT_GAIN
        offset_y -= my * PLANT_GAIN
        error = math.hypot(offset_x, offset_y)
        errors.append(error)
        peak = max(peak, -error)
        if settle is None and error <= 1.6:
            settle = now
    overshoot = max(0.0, -min(errors)) if min(errors) < 0 else 0.0
    jitter = sum(math.hypot(outputs[i][0] - outputs[i - 1][0],
                            outputs[i][1] - outputs[i - 1][1])
                 for i in range(1, len(outputs)))
    return {
        "settle": settle if settle is not None else 1.25,
        "overshoot": overshoot,
        "residual": errors[-1],
        "jitter": jitter,
        "saturated": sum(1 for mx, my in outputs if math.hypot(mx, my) >= settings.get("outputMax", 64) - 1),
    }


def _track(settings: dict) -> dict:
    sim = Simulator(settings)
    offset_x = offset_y = 0.0
    previous_x = previous_y = 0.0
    errors = []
    outputs = []
    for index in range(240):
        now = index * DT
        target_x = 95.0 * math.sin(2 * math.pi * 0.9 * now)
        target_y = 42.0 * math.sin(2 * math.pi * 1.3 * now + 0.7)
        offset_x += target_x - previous_x
        offset_y += target_y - previous_y
        previous_x, previous_y = target_x, target_y
        mx, my = sim.step(_detection(offset_x, offset_y), now, DT)
        outputs.append((mx, my))
        offset_x -= mx * PLANT_GAIN
        offset_y -= my * PLANT_GAIN
        errors.append(math.hypot(offset_x, offset_y))
    rmse = math.sqrt(sum(error * error for error in errors) / len(errors))
    jitter = sum(math.hypot(outputs[i][0] - outputs[i - 1][0],
                            outputs[i][1] - outputs[i - 1][1])
                 for i in range(1, len(outputs)))
    return {"rmse": rmse, "jitter": jitter}


def score(settings: dict) -> tuple[float, dict]:
    step = _step(settings)
    track = _track(settings)
    value = (step["settle"] * 3.0 + step["overshoot"] * 6.0
             + step["residual"] * 0.6 + track["rmse"] * 0.8
             + (step["jitter"] + track["jitter"]) * 0.0015
             + step["saturated"] * 0.02)
    return value, {**step, **track}


def _clamp_params(values: dict) -> dict:
    out = dict(values)
    for key, (low, high) in SPACE.items():
        out[key] = min(high, max(low, float(out[key])))
    return out


def search(base: dict, samples: int = 60, seed: int = 7) -> tuple[dict, list]:
    rng = random.Random(seed)
    best = _clamp_params({key: base[key] for key in KEYS})
    best_score, best_metrics = score(best)
    history = [(best_score, dict(best), best_metrics)]
    for _ in range(samples):
        candidate = dict(best)
        for key in KEYS:
            low, high = SPACE[key]
            candidate[key] = min(high, max(low, candidate[key] * rng.uniform(0.72, 1.38)
                                               + rng.uniform(-0.01, 0.01)))
        value, metrics = score(candidate)
        if value < best_score:
            best, best_score, best_metrics = candidate, value, metrics
            history.append((value, dict(best), metrics))
    for _ in range(24):
        candidate = dict(best)
        for key in KEYS:
            low, high = SPACE[key]
            span = (high - low) * 0.06
            candidate[key] = min(high, max(low, candidate[key] + rng.uniform(-span, span)))
        value, metrics = score(candidate)
        if value < best_score:
            best, best_score, best_metrics = candidate, value, metrics
            history.append((value, dict(best), metrics))
    return best, history


def main() -> int:
    parser = argparse.ArgumentParser(description="AIM control tuner over MCP")
    parser.add_argument("--host", default="192.168.1.34")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--token", default="")
    parser.add_argument("--samples", type=int, default=60)
    parser.add_argument("--apply", action="store_true", help="write the best set to the phone")
    parser.add_argument("--dry-run", action="store_true", help="print only; default when --apply is absent")
    parser.add_argument("--backup", default="tune-backup.json")
    parser.add_argument("--revert", default="", help="restore a backup written by --apply")
    args = parser.parse_args()

    client = Client(args.host, args.port, args.token)
    client.initialize()

    if args.revert:
        backup = json.loads(Path(args.revert).read_text(encoding="utf-8"))
        client.set_config(backup["values"])
        print(json.dumps({"reverted": args.revert, "values": backup["values"]}, ensure_ascii=False))
        return 0

    base = client.config()
    missing = [key for key in KEYS if key not in base]
    if missing:
        raise SystemExit(f"phone is missing settings: {missing}")
    best, history = search(base, args.samples)
    best_score, best_metrics = score(best)
    report = {
        "host": args.host,
        "settings": {key: round(best[key], 4) for key in KEYS},
        "metrics": {key: (round(value, 4) if isinstance(value, float) else value)
                    for key, value in best_metrics.items()},
        "score": round(best_score, 4),
        "improved": best_score < score({key: base[key] for key in KEYS})[0],
    }
    print(json.dumps(report, ensure_ascii=False, indent=2))
    if args.apply:
        Path(args.backup).write_text(json.dumps({
            "at": time.strftime("%Y-%m-%dT%H:%M:%S"),
            "values": {key: base[key] for key in KEYS},
        }, ensure_ascii=False, indent=2), encoding="utf-8")
        applied = client.set_config(report["settings"])
        print(json.dumps({"applied": applied, "backup": str(Path(args.backup).resolve())},
                         ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
