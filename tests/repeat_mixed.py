"""Summarize a repeat pair without applying a device configuration."""
import json
import sys
from audit_mixed import audit, SCENES
from compare_mixed import load_trials, compare

METRICS = ["overall", "overshoot", *SCENES]


def reference_decision(trial):
    """Requires an audited reference-v1 export. Use measured maxima, not summary rows."""
    rows = trial["results"]
    def pair(index):
        matches = [r for r in rows if r["params"] == rows[index]["params"]]
        return dict(score=rows[index]["repeatScore"],
                    overall=max(r["p95Error"] for r in matches),
                    overshoot=max(r["overshoot"] for r in matches),
                    fly=max(r["scenes"]["fly"]["p95Error"] for r in matches),
                    wall=max(r["scenes"]["wall"]["p95Error"] for r in matches))
    baseline, challenger = pair(16), pair(15)
    reasons = [k for k in baseline if challenger[k] > baseline[k]
               or (k == "score" and challenger[k] == baseline[k])]
    if trial.get("repeatPolicy")=="reference-v2":
        ref,alt=[next(r for r in rows[:15] if r["params"]==rows[i]["params"]) for i in (16,15)]
        if challenger["score"]+2.66>=baseline["score"]: reasons.append("margin")
        if alt["score"]>=ref["score"]: reasons.append("initial")
        if rows[15]["score"]>=rows[16]["score"]: reasons.append("retest")
        if alt["p95Error"]+rows[15]["p95Error"]>ref["p95Error"]+rows[16]["p95Error"]: reasons.append("meanP95")
    return dict(reference=baseline, challenger=challenger, blockedBy=reasons)


def mirror_excess(t):
    winners = [r for r in t["results"] if r["params"] == t["best"]]
    limits = {"overall": max(r["p95Error"] for r in winners)}
    limits.update({k: max(r["scenes"][k]["p95Error"] for r in winners) for k in ("fly","wall")})
    measured = dict(overall=t["mirrorP95Error"], fly=t["mirrorFlyP95"], wall=t["mirrorWallP95"])
    return {k: measured[k]-limit for k,limit in limits.items() if measured[k]>limit+1e-9}


def paired_summary(a, b):
    shared = compare(a, b)
    left, right = (audit(t)[2:12] for t in (a,b))
    observed = dict(zip(METRICS, map(max, left, right)))
    # Equal settings matter: a change of winner is not a repeat of the same trial.
    for row in shared:
        values = dict(overall=row["maxP95"], overshoot=row["maxPeak"], **row["maxScene"])
        row["regressions"] = [k for k in METRICS if values[k] > observed[k]]
        row["improvements"] = [k for k in METRICS if values[k] < observed[k]]
    # A review candidate, never an automatic replacement. Require no
    # regression against the worst observed winner on the four priority axes.
    axes = ("overall", "fly", "wall", "overshoot")
    eligible = [r for r in shared if not set(r["regressions"]).intersection(axes)]
    def priority(r):
        return (r["maxScore"], r["maxP95"], r["maxPeak"], tuple(sorted(r["params"].items())))
    review = min(eligible, key=priority) if eligible else None
    verified = [r for r in shared if r["mirrorWins"] == 2]
    diagnosis = {}
    if ("bestRepeatScore" in a) != ("bestRepeatScore" in b):
        raise ValueError("cannot compare different scoring methods")
    if "bestRepeatScore" in a:
        # Distinguish a winner that was never tested again from one that
        # lost a head-to-head repeat. Rank by the unrounded first-pass score.
        def key(row):
            return tuple(sorted(row["params"].items()))
        def ranks(run):
            return {key(row):i for i,row in enumerate(
                sorted(run["results"][:15],key=lambda x:x["score"]),1)}
        ra,rb = ranks(a),ranks(b)
        common = set(ra)&set(rb)
        overlap = [k for k in sorted(common) if ra[k]<=2 and rb[k]<=2]
        for row in shared:
            k=key(row)
            row["firstPassRank"]=[ra[k],rb[k]]
        diagnosis = dict(shortlistOverlap=len(overlap),
                         winnerRankInOther=[rb.get(tuple(sorted(a["best"].items()))), ra.get(tuple(sorted(b["best"].items())))],
                         preferredOnBothShortlists=[dict(k) for k in overlap])
    if a.get("repeatPolicy") in ("reference-v1","reference-v2"):
        diagnosis["decisions"] = [reference_decision(t) for t in (a,b)]
        excess = [mirror_excess(t) for t in (a,b)]
        diagnosis["mirrorExcess"] = excess
        diagnosis["jointDecision"] = "review_mirrors" if verified and not any(excess) else "keep_current"
    return dict(**diagnosis,reviewOnly=review["params"] if review else None,
                reviewMirrorWins=review["mirrorWins"] if review else 0,
                eligibleCount=len(eligible),sameWinner=a["best"] == b["best"], shared=len(shared),
                worstOfWinners=observed,
                delta={k:y-x for k,x,y in zip(METRICS, left, right)},
                repeatedWinner=verified[0]["params"] if verified else None,
                candidates=shared)


if __name__ == "__main__":
    print(json.dumps(paired_summary(*load_trials(sys.argv[1:])),allow_nan=False,indent=2))
