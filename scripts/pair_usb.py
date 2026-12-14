"""Offline consistency check for LanStream aligned.csv. No device commands."""
import csv
from pathlib import Path
from collections import Counter
import sys

def load(path):
    with path.open() as f:
        return [{k:(v if k=='source' else int(v or 0)) for k,v in row.items()} for row in csv.DictReader(f)]

def audit(folder):
    events=load(folder/'aligned.csv')
    writes=load(folder/'usb.csv')
    sync=load(folder/'sync.csv')
    freq=sync[0]['hz']
    if (folder/'anchors.csv').exists():
        bound=max(a['rtt_ticks'] for a in load(folder/'anchors.csv'))/2
    else:
        bound=max(min(a['after']-a['before'] for a in sync[i:i+12]) for i in (0,12))/2
    valid={w['seq'] for w in writes if w['kind']==1 and w['offset']==0 and w['written']>0}
    usb=sorted((e for e in events if e['source']=='usb' and e['seq'] in valid),key=lambda e:e['seq'])
    hid=[e for e in events if e['source']=='hid' and (e['dx'] or e['dy'])]
    # Longest increasing chain of equal (cumulative x,y) endpoints.
    # At a reversal the device can cancel steps before a HID report. Keep a
    # many-to-many group instead of guessing which cancelled count belongs where.
    from bisect import bisect_left
    from collections import defaultdict
    def prefix(events):
        x=y=0
        for e in events:
            x+=e['dx']
            y+=e['dy']
            yield x,y
    positions=defaultdict(list)
    for j,xy in enumerate(prefix(hid)):
        positions[xy].append(j)
    ends=[]
    nodes=[]
    last=None
    for i,xy in enumerate(prefix(usb)):
        for j in reversed(positions[xy]):
            lag=hid[j]['qpc']-usb[i]['start_qpc']
            if lag < -bound or lag > freq*.12+bound:
                continue
            k=bisect_left(ends,j)
            node=(i,j,nodes[k-1] if k else None)
            if k==len(ends):
                ends.append(j)
                nodes.append(node)
            elif j<ends[k]:
                ends[k]=j
                nodes[k]=node
            if i==len(usb)-1 and j==len(hid)-1:
                last=node
    chain=[]
    node=last or (nodes[-1] if nodes else None)
    while node:
        i,j,node=node
        chain.append((i+1,j+1))
    chain.reverse()
    if last is None: chain.append((len(usb),len(hid)))
    totals=Counter()
    a=b=0
    with (folder/'pairs.csv').open('w',newline='') as f:
        out=csv.writer(f)
        out.writerow(['group','usb_seq','dx','dy','candidate_hid_rows','status'])
        for group,(i,j) in enumerate(chain,1):
            left=usb[a:i]
            right=hid[b:j]
            equal=all(sum(e[k] for e in left)==sum(e[k] for e in right) for k in ['dx','dy'])
            ok=left and right and equal and right[0]['qpc']>=left[0]['start_qpc']-bound
            kind=('single' if len(left)==1 else 'group') if ok else 'unresolved'
            totals[kind]+=len(left)
            totals[kind+'_hid']+=len(right)
            refs=' '.join(str(e['seq']) for e in right)
            for e in left:out.writerow([group,e['seq'],e['dx'],e['dy'],refs,kind])
            if not left:out.writerow([group,'','','',refs,kind])
            a,b=i,j
    print(folder.name,len(usb),len(hid),dict(totals))
if __name__=='__main__':
    for n in sys.argv[1:]: audit(Path(n))
