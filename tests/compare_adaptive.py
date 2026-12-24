"""Read-only cross-run comparison for one physical phone and desktop."""
from audit_adaptive import validate
import json
import sys
from pathlib import Path


def compare(first, second):
    ev1,ev2={},{}
    a,b=validate(first,evidence=ev1),validate(second,evidence=ev2)
    def get(job, phase):
        return next(e for e in job["events"] if e["phase"] == phase)
    def key(job):
        e = get(job, "verified_device")
        rec = get(job, "recommendation")
        return (e["modelId"], e["refresh"], e["quality"], e["incremental"],
                rec["fps"], rec["report"]["kind"])
    def pointer(job):
        stored = get(job, 'recommendation').get('pointer')
        initial = [e for e in job['events'] if e['phase']=='pointer_start']
        if stored is None and not initial:
            return None
        fields=('speed','acceleration','threshold1','threshold2')
        if (not stored or len(initial)!=1 or not stored.get('available') or not initial[0].get('available')
                or not all(type(stored.get(k)) is int and stored[k]==initial[0].get(k) for k in fields)
                or not 1<=stored['speed']<=20):
            raise ValueError('invalid or changed Windows pointer settings')
        return tuple(stored[k] for k in fields)
    if pointer(first)!=pointer(second):
        raise ValueError('different Windows pointer settings')
    if key(first) != key(second):
        raise ValueError("different devices, settings or rate")
    if get(first, "paired_result")["qpc"] == get(second, "paired_result")["qpc"]:
        raise ValueError("duplicate job")
    def scores(job):
        runs = get(job, "paired_result")["results"]
        best = {}
        for i in range(len(runs)//2):
            x, y = runs[i], runs[-1-i]
            if min(x["gainX"], y["gainX"], x["gainY"], y["gainY"]) <= 0:
                continue
            k = tuple(sorted(x["params"].items()))
            best[k] = max(x["repeatScore"], best.get(k, 0))
        return best
    left, right = scores(first), scores(second)
    common = left.keys() & right.keys()
    if not common:
        raise ValueError("no common eligible configuration")
    k = min(common, key=lambda k: (max(left[k],right[k]),left[k]+right[k],k))
    same = a["params"] == b["params"]
    modes=[get(job,"paired_result")["repeatPolicy"] for job in (first,second)]
    if modes[0]!=modes[1]:
        raise ValueError("different validation policies")
    if modes[0] in ("cross-grid-v2","cross-grid-v3","cross-grid-v4","cross-grid-v5","cross-grid-v6","cross-grid-v7"):
        # A common finalist can still violate a guard in one independent job.
        shared=ev1.keys() & ev2.keys()
        good=[k for k in shared if ev1[k]["qualified"] and ev2[k]["qualified"]]
        def rank(k):
            return (max(ev1[k]["regret"],ev2[k]["regret"]),
                    max(ev1[k]["cost"],ev2[k]["cost"]),k)
        review=dict(min(good,key=rank)) if good else None
        return dict(fps=a["fps"], common=len(common), sameRecommendation=same,
                    mirroredCommon=len(shared), qualifiedTwice=len(good),
                    reviewOnly=review, confirmedTwice=same and review==a["params"],
                    applied=False)
    return dict(fps=a["fps"], common=len(common), sameRecommendation=same,
                reviewOnly=dict(k), worstScore=max(left[k],right[k]),
                mirroredTwice=same and dict(k)==a["params"], applied=False)


if __name__ == "__main__":
    print(json.dumps(compare(*(json.loads(Path(n).read_text(encoding="utf-8-sig"))
                               for n in sys.argv[1:])), indent=2))
