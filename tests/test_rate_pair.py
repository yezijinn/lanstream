"""Run with two bundled JSON samples or real pc_bench_status exports."""
import copy
import json
import sys
from pathlib import Path
from audit_rate_pair import compare, one

def check(quick, full):
    count = 0
    for job, phase, mutations in [
        (quick, "rate_plan", {"applied": True, "rates": [59, 60], "quality": 1}),
        (quick, "environment", {"modelId":"unrelated", "preview": not one(quick["events"],"environment")["preview"]}),
        (full, "soak", {"seconds": 8, "worstLoss": .027, "completed": 0, "detected": 0,
                        "output": True, "p95UpperMs": float("nan"), "foreground": False, "rootState":"ACTIVE"}),
        (full, "recommendation", {"stable": 1, "recommended": 1})
    ]:
        for field, value in mutations.items():
            other = copy.deepcopy(job)
            other["jobId"] += "-test"
            assert compare(job,other)["applied"] is False
            one(other["events"], phase)[field] = value
            try:
                compare(job,other)
            except ValueError:
                count += 1
            else:
                raise AssertionError((phase, field))
    replay = copy.deepcopy(quick)
    replay["jobId"] += "-partial"
    high = one(replay["events"], "rate_plan")["rates"][-1]
    repeated = [r for r in replay["events"] if r["phase"] == "rate_probe" and r["fps"] == high]
    for r in repeated[1:]:
        replay["events"].remove(r)
    try:
        compare(quick, replay)
    except ValueError:
        count += 1
    else:
        raise AssertionError("missing high repeat")
    for job in (quick,full):
        try:
            compare(job,job)
        except ValueError:
            count += 1
        else:
            raise AssertionError("duplicate")
    print("PASS",count,"rejections")

if __name__ == "__main__":
    check(*(json.loads(Path(f).read_text(encoding="utf-8-sig")) for f in sys.argv[1:]))
