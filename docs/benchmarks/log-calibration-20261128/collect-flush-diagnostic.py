#!/usr/bin/env python3
"""Fixed baseline-only ordinary backlog observations."""
import csv,json,os,subprocess,sys
from pathlib import Path
import hashlib
root=Path(sys.argv[1])
out=root/'flush-diagnostic'
out.mkdir(exist_ok=False)
binary=root/'flush_diagnostic'
env=os.environ.copy()
env['TMPDIR']=str(root/'log-files')
meta={'source_revision':'33239b8d74d9921251d8bb960faa92f66d12e157','variant':'unchanged baseline',
      'affinity':sorted(os.sched_getaffinity(0)),'pairs':5,'records':4097,'body_bytes':64,
      'binary_sha256':hashlib.sha256(binary.read_bytes()).hexdigest(),
      'purpose':'compare existing active batching and closing drain mechanism; not candidate performance'}
(out/'metadata.json').write_text(json.dumps(meta,indent=2)+'\n')
with (out/'samples.csv').open('x',newline='') as f,(out/'observations.jsonl').open('x') as raw:
 w=csv.DictWriter(f,fieldnames=['trial','position','mode','accepted','written','queued_bytes','explicit_fflush','release_through_close_ns','release_cpu_ns','owner_close_ns'],lineterminator='\n')
 w.writeheader()
 for trial in range(1,6):
  modes=('closing','active') if trial%2 else ('active','closing')
  for pos,mode in enumerate(modes,1):
   p=subprocess.run([str(binary),mode],env=env,capture_output=True,text=True,timeout=30)
   raw.write(json.dumps({'trial':trial,'position':pos,'mode':mode,'returncode':p.returncode,'stdout':p.stdout,'stderr':p.stderr})+'\n');raw.flush()
   if p.returncode: raise SystemExit(f'failed: {trial} {mode} rc={p.returncode}')
   lines=[l for l in p.stdout.splitlines() if l.startswith('flush_diagnostic ')]
   assert len(lines)==1
   values=dict(part.split('=',1) for part in lines[0].split()[1:])
   assert values.pop('mode')==mode
   values={k:int(v) for k,v in values.items()}
   assert values['accepted']==values['written']==4097 and values['queued_bytes']>0
   w.writerow({'trial':trial,'position':pos,'mode':mode,**values});f.flush()
   print(trial,mode,values,flush=True)
