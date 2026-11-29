#!/usr/bin/env python3
"""Interleave before/after parser measurements on identical generated inputs."""
import argparse
import hashlib
import json
from pathlib import Path
import random
import statistics
import subprocess
import sys
from benchmark import WORKLOADS,corpus


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--before',type=Path,default=Path('.cache/core-before/artaxerces-bench'))
    ap.add_argument('--after',type=Path,default=Path('build-release/artaxerces-bench'))
    ap.add_argument('--output',type=Path,default=Path('reports/core-optimization.json'))
    ap.add_argument('--sizes',default='1048576,16777216')
    ap.add_argument('--workloads',default=','.join(WORKLOADS))
    ap.add_argument('--attribute-counts',default='',help='Add repeated tags with these attribute counts')
    ap.add_argument('--repeats',type=int,default=5)
    ap.add_argument('--before-commit',default='0d68574')
    args=ap.parse_args()
    if args.repeats < 2: ap.error('Use at least two samples')
    workloads=list(filter(None,args.workloads.split(',')))
    for count in filter(None,args.attribute_counts.split(',')):
        n=int(count)
        if n < 1: ap.error('Attribute counts must be positive')
        name=f'attributes-{n}'
        width=len(str(n-1))
        declarations=' '.join(f'a{i:0{width}} CDATA #REQUIRED' for i in range(n))
        attributes=' '.join(f"a{i:0{width}}='value'" for i in range(n))
        WORKLOADS[name]=(f'<!ELEMENT r (a*)><!ELEMENT a EMPTY><!ATTLIST a {declarations}>', '<r>', f'<a {attributes}/>', '</r>')
        workloads.append(name)
    if not workloads or any(w not in WORKLOADS for w in workloads): ap.error('Choose existing workloads')
    cache=Path('.cache/core-compare');cache.mkdir(parents=True,exist_ok=True)
    variants={'before':str(args.before.resolve()),'after':str(args.after.resolve())}
    report=dict(repeats=args.repeats,platform=__import__('platform').platform(),before_commit=args.before_commit,command=' '.join(sys.argv),
                before_parser_sha256=hashlib.sha256((args.before.parent/'parser.cpp').read_bytes()).hexdigest(),
                after_parser_sha256=hashlib.sha256(Path('src/parser.cpp').read_bytes()).hexdigest(),results=[])
    rng=random.Random(1701)
    def worker(binary,path,mode):
        process=subprocess.run([binary,'artaxerces','stream',mode,str(path)],capture_output=True,text=True,timeout=120)
        if process.returncode:raise RuntimeError(process.stderr)
        return json.loads(process.stdout)
    for size in map(int,args.sizes.split(',')):
        for workload in workloads:
            path=cache/f'{workload}-{size}.xml';info=corpus(path,workload,size)
            for mode in ('wf','dtd'):
                expected=None;samples={'before':[],'after':[]}
                for binary in variants.values():worker(binary,path,mode)
                for _ in range(args.repeats):
                    order=list(variants);rng.shuffle(order)
                    for variant in order:
                        result=worker(variants[variant],path,mode)
                        value=(result['digest'],result['elements'],result['text_bytes'])
                        if expected is None:expected=value
                        if value!=expected:raise RuntimeError('Before/after output mismatch')
                        samples[variant].append(result)
                medians={k:statistics.median(s['seconds'] for s in v) for k,v in samples.items()}
                item=dict(workload=workload,validation=mode,**info,samples=samples,median_seconds=medians,
                          speedup=medians['before']/medians['after'],
                          stdev_seconds={k:statistics.stdev(s['seconds'] for s in v) for k,v in samples.items()},
                          mib_per_second={k:info['bytes']/t/1048576 for k,t in medians.items()})
                report['results'].append(item)
                args.output.parent.mkdir(parents=True,exist_ok=True)
                args.output.write_text(json.dumps(report,indent=2)+'\n')
            print(workload,size,flush=True)
    report['completed']=True;args.output.write_text(json.dumps(report,indent=2)+'\n')

if __name__=='__main__':main()
