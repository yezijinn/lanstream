"""Audit exported pc_tune_status JSON files without connecting to the devices."""
import json
import math
import sys
from pathlib import Path

SCENES = "static drift jump crouch run turn fly wall".split()

def audit(data):
    if not (data["phase"] == "done" and data["pattern"] == "mixed"
            and data["progress"] == data["total"] == len(data["results"]) == 17
            and data["bestOk"] and data["mirrorOk"] and data["mirrorSamples"] > 0
            and data["storedOnPhone"] and data["recommendationReady"]
            and not data["running"] and not data["applied"]):
        raise ValueError("incomplete or applied trial")
    for run in data["results"]:
        scenes = run["scenes"]
        if not run["ok"] or set(scenes) != set(SCENES):
            raise ValueError("missing scene or invalid candidate")
        if sum(s["samples"] for s in scenes.values()) != run["samples"]:
            raise ValueError("scene sample count mismatch")
        for scene in scenes.values():
            err = scene["p95Error"]
            if scene["samples"] < data["durationMs"] // 320 or not math.isfinite(err) or err < 0:
                raise ValueError("invalid scene metrics")
    best = min(data["results"], key=lambda r: r["score"])
    if best["params"] != data["best"] or best["p95Error"] != data["bestP95Error"]:
        raise ValueError("recommendation mismatch")
    return [best["samples"], best["meanError"], best["p95Error"], best["overshoot"],
            *(best["scenes"][name]["p95Error"] for name in SCENES),
            data["mirrorGainX"], data["mirrorGainY"], best["params"]]

if __name__ == "__main__":
    print("file samples mean p95 peak_px", *SCENES, "mirrorX mirrorY params")
    for arg in sys.argv[1:]:
        path = Path(arg)
        row = audit(json.loads(path.read_text(encoding="utf-8-sig")))
        print(path.stem, *(round(n, 3) for n in row[:-1]), row[-1])
