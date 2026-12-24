"""Offline verification for adaptive-mode pc_bench_status exports. No I/O to devices."""
import json
import math
import sys
from pathlib import Path


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def validate_cross(cross, candidates, runs, robust, neutral=False, evidence=None, keep_leader=False, expand=False, stable=False):
    from statistics import median
    def key(i):
        return tuple(runs[i]['params'][k] for k in ('sens','range','outputMax','kp','ki','kd'))
    def blend(x,y):
        return .65*max(x,y)+.35*min(x,y)
    def metrics(r):
        return (r['p95Error'],r['overshoot'],r['scenes']['fly']['p95Error'],r['scenes']['wall']['p95Error'])
    order=sorted(candidates,key=lambda c:(c[0],key(c[1])))
    unique={}
    for _,i in order:
        unique.setdefault(key(i),i)
    indices=list(unique.values())
    def center(i):
        return sum(abs(sum((u[k]<v)-(u[k]>v) for u in unique)) for k,v in enumerate(key(i)))
    finals=indices[:2]
    if len(indices)>2:
        finals.append(min(indices[2:],key=center))
    def anchor(i):
        a=key(i)
        return a[0]==1 and a[4]==a[5]==0
    if neutral:
        refIndex=next((i for i in indices if anchor(i)),None)
        if refIndex is not None and refIndex not in finals:
            finals.append(refIndex)
    if stable:
        refIndex=next((i for i in range(len(runs)//2) if i in indices and key(i)[0]==(1 if neutral else 1.05) and key(i)[4:]==(0,0)),None)
        if refIndex is not None and refIndex not in finals:
            finals.append(refIndex)
    if expand:
        limit=order[0][0]*1.10
        for cost,i in order:
            if len(finals)>=6 or cost>limit:break
            if i in indices and i not in finals:finals.append(i)
    tests=cross['tests']
    check([t['candidate']-1 for t in tests]==(finals+finals[::-1])*(2 if robust else 1),'mirror order')
    ranked=[]
    for j,i in enumerate(finals):
        a,b=runs[i],runs[-1-i]
        group=[t for t in tests if t['candidate']==i+1]
        if robust:
            check([t.get('mirrored') for t in group]==[True,True,False,True],'direction')
        x,y=group[:2]
        for t in group:
            check(len(t['samples'])==8 and min(t['samples'])>0 and all(
                math.isfinite(t[k]) for k in ('gainX','gainY','score','p95','over','fly','wall')),'mirror samples')
        if min(t[k] for t in group for k in ('gainX','gainY'))<=0:
            continue
        combined=blend(blend(a['score'],b['score']),blend(x['score'],y['score']))
        noise=(abs(a['score']-b['score'])+abs(x['score']-y['score']))*.5
        tails=[max(one,two,x[k],y[k]) for one,two,k in zip(metrics(a),metrics(b),('p95','over','fly','wall'))]
        if robust:
            normal=[a['score'],b['score'],group[2]['score']]
            reverse=[t['score'] for t in group if t['mirrored']]
            combined=blend(median(normal),median(reverse))
            noise=2*median(abs(v-median(g)) for g in (normal,reverse) for v in g)
            tails=[max(one,two,*(t[k] for t in group)) for one,two,k in zip(metrics(a),metrics(b),('p95','over','fly','wall'))]
        if stable:
            tails=[]
            for one,two,k,slack in zip(metrics(a),metrics(b),('p95','over','fly','wall'),(.5,3,.5,.5)):
                values=sorted([one,two]+[t[k] for t in group])
                tails.append(max(values[-2],values[-1]-slack))
        ranked.append((combined,key(i),i,tails,noise))
    check(len(ranked)>=2,'too few effective finalists')
    ranked.sort()
    ref=ranked[0]
    margin=min(.15*ref[0],median(r[-1] for r in ranked))
    check(math.isclose(margin,cross['margin'],abs_tol=1e-6),'noise margin')
    eligible=[r for r in ranked if r[0]<=ref[0]+margin and all(x<=y+1 for x,y in zip(r[3],ref[3]))]
    best=min(eligible,key=lambda r:-1 if (neutral and anchor(r[2])) or (stable and r[2]==refIndex) else center(r[2]))
    if keep_leader and ref[2]==indices[0] and ref[0]<ranked[1][0]:
        best=ref
    check(best[2]+1==cross['winner'] and math.isclose(best[0],cross['cost'],abs_tol=1e-6),'cross winner')
    if evidence is not None:
        for cost,_,idx,tails,_ in ranked:
            key=tuple(sorted(runs[idx]['params'].items()))
            evidence[key]=dict(cost=cost,regret=cost-ref[0],tails=tails,
                               qualified=any(row[2]==idx for row in eligible))
    return best[0],best[2]


def validate(job, *, evidence=None):
    check(job['mode']=='adaptive' and job['passed'] and not job['running'], 'unfinished')
    events=job['events']
    check(events[-1]['phase']=='completed', 'completion')
    def phase(name):
        rows=[e for e in events if e['phase']==name]
        check(len(rows)==1,name)
        return rows[0]
    dev=phase('verified_device')
    soak=[e for e in events if e['phase']=='soak'][-1]
    hz=dev['refresh']
    check(soak['pass'] and not dev['root'] and soak['rootState']=='OFF' and
          15<=dev['stable']==soak['fps']<=min(240,hz) and soak['seconds']==dev['seconds']>=180 and
          soak['completed']>=.995*dev['stable']*dev['seconds'] and
          soak['sent']>=soak['completed'] and soak['detected']>=.99*soak['completed'] and
          soak['worstLoss']<=.025 and soak['quality']==dev['quality'] and
          soak['incremental']==dev['incremental'], 'device assessment')
    desk=[e for e in events if e['phase']=='desktop_probe'][-1]
    aligned=[e for e in events if e['phase']=='alignment']
    check(1<=len(aligned)<=4 and [e['passIndex'] for e in aligned]==list(range(1,len(aligned)+1)), 'alignment count')
    seed=next((e for e in events if e['phase']=='image_anchor'),None)
    offset=[seed['offsetX'],seed['offsetY']] if seed else [0,0]
    check(offset==[0,0] or seed['samples']>=3,'unstable anchor')
    for e in aligned:
        check([e['offsetX'],e['offsetY']]==offset,'alignment continuity')
        offset=[offset[0]-e['dx'],offset[1]-e['dy']]
    check(max(abs(aligned[-1][key]) for key in ('dx','dy'))<=3,'static residual')
    paired=phase('paired_result')
    rec=phase('recommendation')
    check([events.index(x) for x in (soak,dev,desk,*aligned,paired,rec)]==
          sorted(events.index(x) for x in (soak,dev,desk,*aligned,paired,rec)), 'phase order')
    check(15<=rec['fps']==desk['fps']==paired['fps']<=dev['stable'] and
          desk['actualFps']>=.95*desk['fps'],'desktop supply')
    check(paired['repeatPolicy'] in ('paired-grid-v1','cross-grid-v2','cross-grid-v3','cross-grid-v4','cross-grid-v5','cross-grid-v6','cross-grid-v7') and paired['mirrorOk'] and
          paired['mirrorGainX']>0 and paired['mirrorGainY']>0 and
          paired['recommendationReady'] and not paired['applied'] and not paired['storedOnPhone'],'mirror')
    runs=paired['results']
    cross=paired.get('cross') if paired['repeatPolicy'] in ('cross-grid-v2','cross-grid-v3','cross-grid-v4','cross-grid-v5','cross-grid-v6','cross-grid-v7') else None
    if paired['repeatPolicy'] in ('cross-grid-v2','cross-grid-v3','cross-grid-v4','cross-grid-v5','cross-grid-v6','cross-grid-v7'):
        check(cross and cross.get('tests'), 'missing cross validation')
    check(len(runs)+(len(cross['tests']) if cross else 0)==paired['progress']==paired['total'] and len(runs)>=2 and len(runs)%2==0, 'grid size')
    n=len(runs)//2
    candidates=[]
    for i in range(n):
        a,b=runs[i],runs[-i-1]
        check(a['params']==b['params'], 'reverse order')
        for r in (a,b):
            check(r['ok'] and set(r['scenes'])==set('static drift jump crouch run turn fly wall'.split()) and all(t['samples']>0 and
                  math.isfinite(t['p95Error']) for t in r['scenes'].values()),'scene coverage')
        cost=.65*max(a['score'],b['score'])+.35*min(a['score'],b['score'])
        check(math.isfinite(cost) and all(math.isclose(cost,r['repeatScore'],abs_tol=1e-6)
              for r in (a,b)), 'score')
        if min(a['gainX'],a['gainY'],b['gainX'],b['gainY'])>0:
            candidates.append((cost,i))
    cost,i=min(candidates)
    if cross:
        v4=paired['repeatPolicy'] in ('cross-grid-v4','cross-grid-v5','cross-grid-v6','cross-grid-v7')
        neutral=v4 and paired['fps']>=200 and rec['report']['kind']=='makcu' and n==15
        if paired['repeatPolicy']=='cross-grid-v7':
            check(cross.get('stableGrid') and paired['fps']<240 and n==15 and rec['report']['kind']=='makcu','stable policy')
        if v4:
            check(cross.get('neutralGrid')==neutral,'neutral policy')
        cost,i=validate_cross(cross,candidates,runs,paired['repeatPolicy']!='cross-grid-v2',neutral,evidence,
            paired['repeatPolicy'] in ('cross-grid-v5','cross-grid-v6') and paired['fps']<200 and rec['report']['kind']=='makcu' and n==15,
            paired['repeatPolicy']=='cross-grid-v6' and paired['fps']<200 and rec['report']['kind']=='makcu' and n==15,
            paired['repeatPolicy']=='cross-grid-v7')
        check(math.isclose(cost,paired['bestRepeatScore'],abs_tol=1e-6),'final cost')
    check(paired['best']==runs[i]['params']==rec['report']['params'] and
          math.isclose(cost,rec['report']['score'],abs_tol=1e-6) and
          rec['report']['modelId']==dev['modelId'] and rec['storedOnPhone'] and not rec['applied'], 'recommendation')
    return dict(hz=hz,fps=desk['fps'],measured=desk['actualFps'],pairs=n,eligible=len(candidates),
                winner=i+1,score=cost,mirror=paired['mirrorP95Error'],fly=paired['mirrorFlyP95'],
                wall=paired['mirrorWallP95'],params=paired['best'])


if __name__=='__main__':
    for name in sys.argv[1:]:
        print(name,validate(json.loads(Path(name).read_text(encoding='utf-8-sig'))))
