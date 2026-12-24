"""Compare repeated trials of the same frame rate and build. No device writes."""
from pathlib import Path
import json
import re
import sys
from audit_mixed import audit, SCENES


def compare(*runs):
    for trial in runs:
        audit(trial)
    if len(runs) < 2 or len({r["durationMs"] for r in runs}) != 1:
        raise ValueError("need at least two equal-duration runs")
    if len({json.dumps(r["results"], sort_keys=True) for r in runs}) != len(runs):
        raise ValueError("duplicate trial")
    if any("fps" in r for r in runs) and (len({r.get("fps") for r in runs}) != 1
            or any(type(r.get("fps")) is not int or r["fps"] <= 0 for r in runs)):
        raise ValueError("different or invalid FPS")
    if len({r["results"][0].get("sampleSleepMs") for r in runs}) != 1:
        raise ValueError("different sampling intervals")
    if len({r.get("repeatPolicy") for r in runs})!=1:
        raise ValueError("different repeat policies")
    maps = []
    for trial in runs:
        by_params = {}
        for row in trial["results"]:
            signature = tuple(sorted(row["params"].items()))
            by_params.setdefault(signature, []).append(row)
        maps.append(by_params)
    common = set.intersection(*(set(m) for m in maps))
    if not common:
        raise ValueError("no comparable candidates")
    rows = []
    for key in sorted(common):
        samples = [row for m in maps for row in m[key]]
        rows.append(dict(params=dict(key), observations=len(samples),
                         maxScore=max(r["score"] for r in samples),
                         maxP95=max(r["p95Error"] for r in samples),
                         maxPeak=max(r["overshoot"] for r in samples),
                         maxScene={s:max(r["scenes"][s]["p95Error"] for r in samples)
                                   for s in SCENES},
                         mirrorWins=sum(trial["best"] == dict(key) for trial in runs)))
    return sorted(rows,key=lambda r:(r["maxScore"],r["maxP95"],r["maxPeak"]))


def load_trials(paths):
    trials, rates, builds = [], set(), set()
    for path in map(Path, paths):
        trial = json.loads(path.read_text(encoding="utf-8-sig"))
        match = re.fullmatch(r"(?:final|reverse)([0-9]+)_([0-9]+)", path.stem)
        if match:
            if int(match[2]) <= 0:
                raise ValueError("invalid FPS")
            builds.add(match[1])
            rates.add(int(match[2]))
        if "fps" in trial:
            if type(trial["fps"]) is not int or trial["fps"] <= 0:
                raise ValueError("invalid FPS")
            rates.add(trial["fps"])
        elif not match:
            raise ValueError("missing FPS, use final<batch>_<fps> or reverse<batch>_<fps>")
        trials.append(trial)
    if len(rates) != 1 or len(builds) > 1:
        raise ValueError("different FPS or batch")
    return trials


if __name__ == "__main__":
    print(json.dumps(compare(*load_trials(sys.argv[1:])), indent=2, allow_nan=False))
