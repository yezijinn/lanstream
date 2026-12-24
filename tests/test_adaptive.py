"""Mutation tests for the paired-grid audit. Uses a real sanitized job."""
import sys
import json
from pathlib import Path
from copy import deepcopy
from audit_adaptive import validate


def test(job):
    validate(job)
    count = 0
    def reject(phase, path, value):
        nonlocal count
        copy=deepcopy(job)
        row=next(e for e in copy["events"] if e["phase"]==phase)
        for key in path[:-1]:
            row=row[key]
        row[path[-1]]=value
        try:
            validate(copy)
        except ValueError:
            count+=1
            return
        raise AssertionError(path)
    for field,value in [("applied",True),("storedOnPhone",False),("fps",1)]:
        reject("recommendation",[field],value)
    for field,value in [("mirrorOk",False),("mirrorGainX",0),("mirrorGainY",-1),
                        ("recommendationReady",False),("progress",0),("storedOnPhone",True)]:
        reject("paired_result",[field],value)
    for path,value in [(["params","sens"],9),(["ok"],False),(["score"],1e6),
                       (["scenes","wall","samples"],0),(["repeatScore"],-1)]:
        reject("paired_result",["results",-1]+path,value)
    for field,value in [("seconds",1),("completed",0),("worstLoss",.2),("rootState","ACTIVE")]:
        reject("soak",[field],value)
    reject('alignment',['offsetY'],900)
    reject('alignment',['dx'],999)
    paired=next(e for e in job["events"] if e["phase"]=="paired_result")
    if paired["repeatPolicy"] in ("cross-grid-v4","cross-grid-v5","cross-grid-v6","cross-grid-v7"):
        reject("paired_result",["cross","neutralGrid"],not paired["cross"]["neutralGrid"])
    if paired["repeatPolicy"] in ("cross-grid-v3","cross-grid-v4","cross-grid-v5","cross-grid-v6","cross-grid-v7"):
        reject("paired_result",["cross","tests",0,"mirrored"],False)
        reject("paired_result",["cross","tests",-1,"gainY"],float('nan'))
    if paired["repeatPolicy"] in ("cross-grid-v2","cross-grid-v3","cross-grid-v4","cross-grid-v5","cross-grid-v6","cross-grid-v7"):
        for field in ("winner","margin","cost"):
            reject("paired_result",["cross",field],-1)
        for path,value in [(["candidate"],999),(["samples",2],0),(["score"],float('nan')),
                           (["gainX"],float('inf')), (["wall"],float('nan'))]:
            reject("paired_result",["cross","tests",0]+path,value)
        reject("paired_result",["cross","tests"],[])
        reject("paired_result",["bestRepeatScore"],-1)
    print("PASS", count,"invalid exports rejected")


if __name__=="__main__":
    test(json.loads(Path(sys.argv[1]).read_text(encoding="utf-8-sig")))
