"""Audit exported pc_tune_status JSON files without connecting to the devices."""
import json
import math
import sys
from pathlib import Path

SCENES = "static drift jump crouch run turn fly wall".split()

def score_terms(run):
    """LanStream 1.27.18 MAKCU mixed, in pixels with score weights applied."""
    e = {k:v["p95Error"] for k,v in run["scenes"].items()}
    over, p95 = run["overshoot"], run["p95Error"]
    return dict(mean=run["meanError"], worst=.2*run["worstP95"],
                overall=1.1*p95+.35*max(0,p95-4)+1.4*max(0,p95-6)+.85*max(0,p95-4.25),
                fly=.67*e["fly"]+.85*max(0,e["fly"]-5),
                wall=.42*max(0,e["wall"]-6)+1.10*max(0,e["wall"]-7),
                motion=.12*(e["run"]+e["turn"])+.25*e["static"],
                overshoot=.15*over+.38*max(0,over-4)+max(0,over-5), effort=.02*run["effort"])


def audit(data):
    try:
        return _audit(data)
    except (KeyError, TypeError, AttributeError, OverflowError) as exc:
        raise ValueError("invalid trial structure") from exc


def _audit(data):
    for k in ("bestOk", "mirrorOk", "storedOnPhone", "recommendationReady", "running", "applied"):
        if type(data[k]) is not bool:
            raise ValueError("invalid flag")
    if not (data["phase"] == "done" and data["pattern"] == "mixed"
            and data["progress"] == data["total"] == len(data["results"]) == 17
            and data["bestOk"] and data["mirrorOk"] and data["mirrorSamples"] > 0
            and data["storedOnPhone"] and data["recommendationReady"]
            and not data["running"] and not data["applied"]):
        raise ValueError("incomplete or applied trial")
    def check_number(value):
        if type(value) not in (float, int) or not math.isfinite(value) or value < 0:
            raise ValueError("invalid numeric measurement")
    if type(data["mirrorSamples"]) is not int or type(data["durationMs"]) is not int or data["durationMs"] <= 0:
        raise ValueError("invalid duration")
    for k in ("mirrorGainX", "mirrorGainY", "mirrorSamples"):
        check_number(data[k])
    if "repeatPolicy" in data and (data["repeatPolicy"] not in ("reference-v1","reference-v2") or "bestRepeatScore" not in data):
        raise ValueError("invalid repeat policy")
    stable=data.get("repeatPolicy")=="reference-v2"
    if stable and data.get("repeatMargin")!=2.66:
        raise ValueError("invalid repeat margin")
    dense = any("sampleSleepMs" in r for r in data["results"])
    for run in data["results"]:
        if dense and run.get("sampleSleepMs") != 5:
            raise ValueError("inconsistent sampling mode")
        for k in ("samples", "meanError", "score", "p95Error", "overshoot", "worstP95"):
            check_number(run[k])
        if set(run["params"]) != set("kd ki kp sens range outputMax".split()):
            raise ValueError("incomplete candidate")
        for v in run["params"].values():
            check_number(v)
        scenes = run["scenes"]
        if run["ok"] is not True or set(scenes) != set(SCENES):
            raise ValueError("missing scene or invalid candidate")
        if sum(s["samples"] for s in scenes.values()) != run["samples"]:
            raise ValueError("scene sample count mismatch")
        for scene in scenes.values():
            err = scene["p95Error"]
            check_number(err)
            if type(scene["samples"]) is not int or scene["samples"] < max(1, data["durationMs"] // (80 if dense else 320)):
                raise ValueError("invalid scene metrics")
        if max(s["p95Error"] for s in scenes.values()) != run["worstP95"]:
            raise ValueError("worst scene mismatch")
        if dense:
            check_number(run["effort"])
            # Two non-negative interpolated scene tails are not exported.
            if sum(score_terms(run).values()) > run["score"] + 1e-9:
                raise ValueError("candidate score mismatch")
            if stable:
                for key in ("flyTail","wallTail"):
                    check_number(run[key])
                score=sum(score_terms(run).values())+.45*run["flyTail"]+.55*run["wallTail"]
                if not math.isclose(score,run["score"],abs_tol=1e-9,rel_tol=1e-12):
                    raise ValueError("score components disagree")
    runs = data["results"]
    best = min(runs, key=lambda r: r["score"])
    if "bestRepeatScore" in data or any("repeatScore" in r for r in runs):
        for k in ("mirrorP95Error", "mirrorFlyP95", "mirrorWallP95", "bestRepeatScore"):
            check_number(data[k])
        if len({tuple(sorted(r["params"].items())) for r in runs[:15]}) != 15:
            raise ValueError("duplicate shortlist parameters")
        finalists = sorted(range(15), key=lambda i:runs[i]["score"])[:2]
        if "repeatPolicy" in data:
            ref=dict(sens=1.1,outputMax=7,range=.7,kp=.8,ki=.01,kd=0)
            if not dense or runs[12]["params"]!=ref:
                raise ValueError("wrong reference")
            finalists=[12,next(i for i in finalists if i!=12)]
        if {i for i,r in enumerate(runs) if "repeatScore" in r} != {*finalists,15,16}:
            raise ValueError("incorrect repeat membership")
        pairs = []
        for first, second in zip(finalists, (16,15)):
            a, b = runs[first], runs[second]
            if a["params"] != b["params"]:
                raise ValueError("repeated parameters changed")
            worse, better = sorted([a,b], key=lambda r:-r["score"])
            cost = .65*worse["score"] + .35*better["score"]
            for r in (a,b):
                check_number(r["repeatScore"])
                if not math.isclose(cost, r["repeatScore"], rel_tol=1e-12):
                    raise ValueError("repeat score mismatch")
            pairs.append(worse)
        best = min(pairs, key=lambda r:r["repeatScore"])
        if "repeatPolicy" in data:
            def worst(i):
                rows=(runs[finalists[i]],runs[16-i])
                return [max(r[k] for r in rows) for k in ("p95Error","overshoot")] + [
                    max(r["scenes"][k]["p95Error"] for r in rows) for k in ("fly","wall")]
            if stable:
                ref,alt=(runs[i] for i in finalists)
                if (pairs[1]["repeatScore"]+2.66>=pairs[0]["repeatScore"]
                    or alt["score"]>=ref["score"] or runs[15]["score"]>=runs[16]["score"]
                    or alt["p95Error"]+runs[15]["p95Error"]>ref["p95Error"]+runs[16]["p95Error"]):
                    best=pairs[0]
            if any(c>b for c,b in zip(worst(1),worst(0))):
                best=pairs[0]
        if data["bestRepeatScore"] != best["repeatScore"]:
            raise ValueError("incorrect repeat winner")
    for v in data["best"].values():
        check_number(v)
    check_number(data["bestP95Error"])
    if best["params"] != data["best"] or best["p95Error"] != data["bestP95Error"]:
        raise ValueError("recommendation mismatch")
    for exported, measured in (("bestScore", "score"), ("bestMeanError", "meanError"), ("overshoot", "overshoot")):
        check_number(data[exported])
        if data[exported] != best[measured]:
            raise ValueError("recommendation summary mismatch")
    return [best["samples"], best["meanError"], best["p95Error"], best["overshoot"],
            *(best["scenes"][name]["p95Error"] for name in SCENES),
            data["mirrorGainX"], data["mirrorGainY"], best["params"]]

if __name__ == "__main__":
    print("file samples mean p95 peak_px", *SCENES, "mirrorX mirrorY params")
    for arg in sys.argv[1:]:
        path = Path(arg)
        row = audit(json.loads(path.read_text(encoding="utf-8-sig")))
        print(path.stem, *(round(n, 3) for n in row[:-1]), row[-1])
