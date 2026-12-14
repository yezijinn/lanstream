"""Verify per-rate ROOT ABBA evidence from desktop MCP. No device access."""
import json
import sys
from pathlib import Path
from statistics import mean


def require(value, message):
    if not value:
        raise ValueError(message)


def better(x, y):
    if x["pass"] != y["pass"]:
        return x["pass"]
    def loss(row):
        if "downstreamLoss" in row:
            return 1 - row["completed"] / row["sent"] if row["sent"] else 1
        return 1 - row["completed"] / (row["fps"] * row["seconds"])
    if abs(loss(x) - loss(y)) > 0.003:
        return loss(x) < loss(y)
    return x["p95UpperMs"] + 0.1 < y["p95UpperMs"]


def audit(path):
    rows = [json.loads(line) for line in Path(path).read_text(encoding="utf-8-sig").splitlines()]
    require(rows[0]["mode"] == "scheduler" and rows[-1]["phase"] == "completed", "incomplete")
    group = []
    rates = set()
    print("fps offMean onMean offP95 onP95 sent completed recommendRoot")
    for row in rows:
        if row["phase"] == "option":
            require(row["running"] and row["foreground"] and not row["output"], "state changed")
            require(row["thermal"] < 3 and row["quality"] == 88 and row["seconds"] == 10, "conditions")
            require(row["detected"] <= row["completed"] <= row["sent"], "counts")
            passed = (row["completed"] >= row["fps"] * 10 * .995 and row["worstLoss"] <= .025
                      and row["p95UpperMs"] > 0 and row["detected"] >= .99 * row["completed"])
            require(passed == row["pass"], "verdict")
            group.append(row)
        elif row["phase"] == "scheduler":
            require(row["fps"] not in rates and len(group) == 4, "invalid ABBA group")
            rates.add(row["fps"])
            for item, enabled in zip(group, (False, True, True, False)):
                require(item["fps"] == row["fps"] and item["incremental"] == group[0]["incremental"], "mixed")
                require(item["root"] == enabled and item["rootState"] == ("ACTIVE" if enabled else "OFF"), "ROOT")
            a, b, c, d = group
            recommend = b["pass"] and c["pass"] and better(b, a) and better(c, d)
            require(recommend == row["rootRecommended"], "recommendation")
            require(all(x["pass"] for x in group) == row["allPassed"], "verdict")
            print(row["fps"], *(round(mean(x[key] for x in pair), 4)
                  for key in ("meanMs", "p95UpperMs") for pair in ((a, d), (b, c))),
                  *(sum(x[key] for x in group) for key in ("sent", "completed")), recommend)
            group.clear()
    require(rates and not group, "missing summary")


if __name__ == "__main__":
    audit(sys.argv[1])
