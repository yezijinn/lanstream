"""Cross-check two pc_bench_status JSON exports. Read only, no device writes."""
import json
import math
import sys
from pathlib import Path


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def one(events, phase):
    rows = [e for e in events if e["phase"] == phase]
    require(len(rows) == 1, "missing/duplicate " + phase)
    return rows[0]


def inspect_run(job):
    require(job["passed"] is True and job["running"] is False, "unfinished job")
    rows = job["events"]
    require(rows[-1]["phase"] == "completed", "no completion marker")
    env = one(rows, "environment")
    hz = env["refresh"]
    require(24 <= hz <= 1000 and env["targetFps"] == min(hz, 240), "invalid ceiling")
    quick = job["mode"] == "rateplan"
    require(quick or job["mode"] == "assess", "unsupported mode")
    result = one(rows, "rate_plan" if quick else "recommendation")
    require(result["refresh"] == hz and result["modelId"] == env["modelId"], "environment changed")
    samples = [e for e in rows if e["phase"] == ("rate_probe" if quick else "soak")]
    require(samples and rows.index(samples[-1]) < rows.index(result), "missing measurement")
    passed = []
    for e in samples:
        if not e["pass"]:
            continue
        target = e["fps"] * e["seconds"]
        require(e["seconds"] == 8 if quick else e["seconds"] >= 180, "duration")
        require(15 <= e["fps"] <= min(hz, 240), "outside ceiling")
        require(.995 * target <= e["completed"] <= e["sent"], "completion budget")
        require(.99 * e["completed"] <= e["detected"] <= e["completed"], "detection coverage")
        require(0 <= e["worstLoss"] <= .025 and math.isfinite(e["p95UpperMs"])
                and e["p95UpperMs"] > 0, "loss or latency")
        require(e["foreground"] and e["output"] is False, "phone state")
        require(e["rootState"] == ("ACTIVE" if e["root"] else "OFF"), "scheduler state")
        require(all(e[k] == result[k] for k in ("quality", "incremental")), "decoder changed")
        passed.append(e)
    require(passed and (quick or samples[-1]["pass"]), "no verified sample")
    if quick:
        rates = result["rates"]
        require(result["applied"] is False and rates and rates == sorted(set(rates)), "invalid plan")
        measured = [e["fps"] for e in passed]
        high = rates[-1]
        require(not any(e["root"] for e in passed) and high == max(f for f in set(measured) if measured.count(f) >= 2), "unconfirmed high tier")
        low = high * 85 // 100
        require(rates == ([low, high] if low in measured else [high]), "unverified tier")
    else:
        last = passed[-1]
        require(last["fps"] == result["recommended"] == result["stable"]
                and last["seconds"] == result["seconds"] and last["root"] == result["root"], "unverified recommendation")
        rates = [last["fps"]]
    key = (job["mode"], env["modelId"], hz, env["explicitRefresh"], env["preview"],
           env["blackout"], env["score"], env["iou"], env["seconds"], env["qualityFloor"],
           passed[-1]["phone"], passed[-1]["rootState"], result["quality"], result["incremental"])
    return key, rates, max(e["p95UpperMs"] for e in passed if e["fps"] == rates[-1])


def compare(a, b):
    require(a["jobId"] != b["jobId"], "same job twice")
    first, second = inspect_run(a), inspect_run(b)
    require(first[0] == second[0], "different conditions or decoder choice")
    require(first[1] == second[1], "different rates, keep existing settings")
    return dict(rates=first[1], worstPhoneP95Ms=max(first[2], second[2]), applied=False)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("audit_rate_pair.py first.json second.json")
    try:
        print(json.dumps(compare(*(json.loads(Path(p).read_text(encoding="utf-8-sig")) for p in sys.argv[1:]))))
    except (OSError, KeyError, TypeError, ValueError, IndexError, OverflowError) as exc:
        sys.exit("HOLD: " + str(exc))
