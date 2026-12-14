"""Audit an assess timeline offline. Usage: python tests/check_assessment.py timeline.jsonl"""
import json
import math
import sys
from pathlib import Path


def check(condition, message):
    if not condition:
        raise ValueError(message)


def audit(events):
    check(events[0]["mode"] == "assess", "not an assessment")
    env = next(e for e in events if e["phase"] == "environment")
    last = None
    winner = None
    samples = 0
    for e in events:
        phase = e["phase"]
        if phase == "interval":
            if last is None:
                total = done = 0
                worst = 0
            else:
                check(e["seconds"] > last["seconds"], "non-monotonic clock")
            count = e["alignedSent"]
            received = e["completed"]
            check(total <= count and done <= received <= count, "count mismatch")
            check(e["detected"] <= received and e["foreground"] and e["running"]
                  and not e["output"] and e["thermal"] < 3, "invalid conditions")
            if received:
                check(e["lastSequence"] - e["firstSequence"] + 1 >= received, "sequence mismatch")
            loss = max(0, 1 - (received - done) / (count - total)) if count > total else 1
            check(math.isclose(loss, e["intervalLoss"], abs_tol=1e-10), "window loss mismatch")
            worst = max(worst, loss)
            total, done, last = count, received, e
            samples += 1
        elif phase in ("option", "probe", "retry", "quality", "soak"):
            check(last and last["qpc"] <= e["qpc"] and last["seconds"] == e["seconds"],
                  "missing interval")
            check(e["quality"] >= 70 and (not e["root"] or e["rootState"] == "ACTIVE"), "settings")
            check(math.isclose(worst, e["worstLoss"], abs_tol=1e-10), "worst loss mismatch")
            budget = e["fps"] * e["seconds"]
            full = phase != "soak" or e["seconds"] == env["seconds"]
            if full:
                check(total == e["sent"], "missing suffix")
            passed = (full and .995 * budget <= done <= e["sent"] and worst <= .025
                      and e["p95UpperMs"] > 0 and e["detected"] >= .99 * done)
            check(passed == e["pass"], "verdict mismatch")
            print(phase, e["fps"], e["seconds"], done, e["sent"], round(100*done/budget, 3), passed)
            if phase == "soak" and passed:
                winner = e
            last = None
        elif phase == "recommendation":
            check(winner and e["stable"] == winner["fps"] and e["modelId"] == env["modelId"]
                  and e["recommended"] == min(env["refresh"], winner["fps"])
                  and all(e[k] == winner[k] for k in ("quality", "incremental", "root", "seconds")),
                  "unverified recommendation")
    check(last is None and events[-1]["phase"] == "completed"
          and events[-2]["phase"] == "recommendation", "incomplete run")
    print("PASS", samples, "windows")


if __name__ == "__main__":
    audit([json.loads(line) for line in Path(sys.argv[1]).read_text(encoding="utf-8-sig").splitlines()])
