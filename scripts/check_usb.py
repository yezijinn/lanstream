from pathlib import Path
import sys,csv,statistics as st,json
def rows(f):
 with open(f) as h:return [{k:v if k=='source' else int(v or 0) for k,v in row.items()} for row in csv.DictReader(h)]
for name in sys.argv[1:]:
 p=Path(name)
 r=rows(p/'aligned.csv')
 sync=rows(p/'sync.csv')
 err=[min((x['after']-x['before'])/x['hz']*500 for x in sync[i:i+12]) for i in [0,12]]
 hz=sync[0]['hz']
 usb=rows(p/'usb.csv')
 m=[x for x in usb if x['kind']==1 and not x['offset']]
 if (p/"anchors.csv").exists(): err=[x["rtt_ticks"]/x["hz"]*500 for x in rows(p/"anchors.csv")]
 q=sorted((x['start_ns']-x['issued_ns'])/1e6 for x in m[16:])
 if not q:print(p.name,'no non-calibration motions');continue
 print(p.name,'RTT/2',err,'cmd',len(m),'wait mean/p95/max', [round(x,4) for x in (st.mean(q),q[int(.95*len(q))],max(q))])
 u=[x for x in r if x['source']=='usb' and x['kind']==1]
 h=[x for x in r if x['source']=='hid' and (x['dx'] or x['dy'])]
 print('hid',len(h),'net',[[sum(x[k] for x in seq) for k in ('dx','dy')] for seq in (u,h)])
 for i,x in enumerate(r):
  if x['source']=='hid' and (x['mask_or_flags']&2):
   after=[((z['qpc']-x['qpc'])*1000/hz,z['dx'],z['dy']) for z in h if 0<z['qpc']-x['qpc']<=hz]
   print('after UP',len(after),after[:4])
 for i,x in enumerate(usb):
  if x['kind']==4 and not (x['state']&1):
   prev=[z for z in m if z['end_ns']<=x['start_ns']]
   if not prev:continue
   last=prev[-1]
   print('last write to phone UP',(x['start_ns']-last['end_ns'])/1e6,'ms',last['dx'],last['dy'],'post-UP writes',len([z for z in m if 0<z['start_ns']-x['start_ns']<=1e9]))
