"""Negative controls for offline mixed-trial analysis. Pass two genuine JSON files."""
from copy import deepcopy
import sys
from compare_mixed import compare, load_trials
from audit_mixed import audit
from repeat_mixed import paired_summary


def reject(fn, *args):
    try:
        fn(*args)
    except ValueError:
        return
    raise AssertionError("invalid input accepted")


def main(files):
    a, b = load_trials(files)
    assert compare(a,b) == compare(b,a)
    forward, reverse = paired_summary(a,b), paired_summary(b,a)
    for left,right in zip(forward["candidates"],reverse["candidates"],strict=True):
        if "firstPassRank" in left:
            assert left["firstPassRank"] == right["firstPassRank"][::-1]
        assert {k:v for k,v in left.items() if k!="firstPassRank"} == {k:v for k,v in right.items() if k!="firstPassRank"}
    if "shortlistOverlap" in forward:
        assert forward["shortlistOverlap"] == reverse["shortlistOverlap"]
        assert forward["winnerRankInOther"] == reverse["winnerRankInOther"][::-1]
    for key in ("reviewOnly","reviewMirrorWins","eligibleCount"):
        assert forward[key] == reverse[key]
    if forward["reviewOnly"]:
        row = next(r for r in forward["candidates"] if r["params"]==forward["reviewOnly"])
        assert not set(row["regressions"]).intersection(("overall","overshoot","fly","wall"))
    if a["results"][0].get("sampleSleepMs"):
        x=deepcopy(a)
        del x["results"][0]["sampleSleepMs"]
        reject(audit,x)
        x=deepcopy(a)
        x["results"][0]["scenes"]["fly"]["samples"]=40
        x["results"][0]["samples"]=sum(s["samples"] for s in x["results"][0]["scenes"].values())
        reject(audit,x)
    assert forward["worstOfWinners"] == reverse["worstOfWinners"]
    assert all(forward["delta"][k] == -v for k,v in reverse["delta"].items())
    assert forward["repeatedWinner"] == (a["best"] if a["best"] == b["best"] else None)
    if a["results"][0].get("sampleSleepMs")==5:
        for k in ("effort","score","meanError","overshoot"):
            x=deepcopy(a)
            x["results"][4][k]=0 if k=="score" else 1e8
            reject(audit,x)
        print("PASS 4 score lower-bound checks")
    if "repeatPolicy" in a:
        assert forward["decisions"] == reverse["decisions"][::-1]
        assert forward["jointDecision"] == reverse["jointDecision"]
        assert forward["mirrorExcess"] == reverse["mirrorExcess"][::-1]
        for key,axis in (("mirrorP95Error","overall"), ("mirrorFlyP95","fly"), ("mirrorWallP95","wall")):
            changed=paired_summary(dict(a,**{key:1e5}),b)
            assert changed["jointDecision"]=="keep_current" and axis in changed["mirrorExcess"][0]
        for t,r in zip((a,b),forward["decisions"]):
            assert t["results"][16 if r["blockedBy"] else 15]["params"] == t["best"]
        reject(audit,dict(a,repeatPolicy="unknown"))
        x=deepcopy(a)
        x["results"][12]["params"]["ki"]=.009
        reject(audit,x)
        x=deepcopy(a)
        x["results"][16],x["results"][15]=x["results"][15],x["results"][16]
        reject(audit,x)
        print("PASS policy, baseline and repeat order checks")
    if a.get("repeatPolicy")=="reference-v2":
        reject(audit,dict(a,repeatMargin=0))
        for k in ("flyTail","wallTail","score"):
            x=deepcopy(a)
            x["results"][3][k]+=.01
            reject(audit,x)
        print("PASS tail, score and margin checks")
    reject(compare, a, deepcopy(a))
    reject(compare, dict(a, fps=165), dict(b, fps=240))
    reject(compare, dict(a, fps=165), b)
    reject(audit, dict(a, storedOnPhone="false"))
    reject(audit, dict(a, mirrorSamples=2.5))
    reject(audit, {})
    reject(audit, dict(a, results=None))
    reject(audit, dict(a, best=dict(a["best"], ki=False)))
    for field in ("score", "overshoot", "meanError", "p95Error", "worstP95"):
        for value in (float("nan"), float("inf"), -1, True):
            x = deepcopy(a)
            x["results"][-1][field] = value
            reject(audit, x)
    for field in ("bestScore", "bestMeanError", "overshoot", "bestP95Error"):
        x = deepcopy(a)
        x[field] += 1
        reject(audit, x)
    x = deepcopy(a)
    x["results"][0]["params"].pop("range")
    reject(audit, x)
    x = deepcopy(a)
    x["results"][0]["worstP95"] += 1
    reject(audit, x)
    if "bestRepeatScore" in a:
        for k in ("bestRepeatScore","mirrorWallP95","mirrorP95Error","mirrorFlyP95"):
            x=deepcopy(a)
            del x[k]
            reject(audit,x)
        for k in ("score","repeatScore"):
            x=deepcopy(a)
            x["results"][-1][k]+=1
            reject(audit,x)
        x=deepcopy(a)
        x["results"][-1]["params"]["sens"]+=.05
        reject(audit,x)
        print("PASS 7 repeat checks")
    print("PASS order invariance and 34 invalid trial checks")


if __name__ == "__main__":
    main(sys.argv[1:])
