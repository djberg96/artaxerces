#!/usr/bin/env python3
"""Measure grammar allocation lifetimes separately from parse throughput."""
import argparse
import hashlib
import json
from pathlib import Path
import platform
import random
import shlex
import statistics
import subprocess
import sys


def fixture(path, kind, count):
    declarations=['<!ELEMENT r ANY>']
    body=[]
    if kind in ('models','mixed'): declarations.append('<!ELEMENT leaf EMPTY>')
    for i in range(count):
        name=f"n{i}" if kind!='long-names' else 'element_'+'n'*64+str(i)
        if kind=='attributes':
            # Forward declarations exercise replacement of populated records.
            declarations.append(f"<!ATTLIST {name} kind (x|y) 'x' tags NMTOKENS 'one two' id ID #IMPLIED>")
        model='(leaf,n'+str(i)+'?)' if kind=='models' else '(#PCDATA|leaf)*' if kind=='mixed' else 'EMPTY'
        declarations.append(f'<!ELEMENT {name} {model}>')
        if kind=='models': body.append(f'<{name}><leaf/></{name}>')
        elif kind=='mixed': body.append(f'<{name}>text<leaf/></{name}>')
        else: body.append(f'<{name}/>')
    # Keep the original unused-catalog fixture, including its growth boundary.
    if kind=='catalog': body=[]
    path.write_text('<!DOCTYPE r ['+''.join(declarations)+']><r>'+''.join(body)+'</r>')
    return dict(bytes=path.stat().st_size,sha256=hashlib.sha256(path.read_bytes()).hexdigest())


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--before',type=Path,default=Path('.cache/grammar-before'))
    ap.add_argument('--after',type=Path,default=Path('build-release'))
    ap.add_argument('--before-commit',default='c78556d')
    ap.add_argument('--counts',default='64,1024,4096')
    ap.add_argument('--repeats',type=int,default=5)
    ap.add_argument('--output',type=Path,default=Path('reports/grammar-allocation.json'))
    args=ap.parse_args()
    if args.repeats<2: ap.error('Use at least two timed samples')
    counts=list(map(int,args.counts.split(',')))
    if any(n<1 for n in counts): ap.error('Counts must be positive')
    variants={'before':args.before.resolve(),'after':args.after.resolve()}
    cache=Path('.cache/grammar-audit');cache.mkdir(parents=True,exist_ok=True)
    rng=random.Random(1701)
    report=dict(command=shlex.join(sys.argv),platform=platform.platform(),before_commit=args.before_commit,repeats=args.repeats,
                before_parser_sha256=hashlib.sha256((args.before/'parser.cpp').read_bytes()).hexdigest(),
                after_parser_sha256=hashlib.sha256(Path('src/parser.cpp').read_bytes()).hexdigest(),
                profiler_sha256=hashlib.sha256(Path('benchmarks/memory_profile.cpp').read_bytes()).hexdigest(),results=[])
    args.output.parent.mkdir(parents=True,exist_ok=True)
    def save():args.output.write_text(json.dumps(report,indent=2)+'\n')
    def run(directory,worker,mode,path):
        command=[str(directory/worker)]
        if worker=='artaxerces-bench': command+=['artaxerces','stream']
        proc=subprocess.run(command+[mode,str(path)],capture_output=True,text=True,timeout=120)
        if proc.returncode: raise RuntimeError(f'{command}: {proc.stderr}')
        return json.loads(proc.stdout)
    cases=[(kind,n) for kind in ('catalog','attributes','models','mixed','long-names') for n in counts]
    cases += [('catalog',n) for n in (4095,4097,8192) if n not in counts]
    for kind,count in cases:
        path=cache/f'{kind}-{count}.xml';info=fixture(path,kind,count)
        for mode in ('wf','dtd'):
            profiles={k:run(v,'artaxerces-memory',mode,path) for k,v in variants.items()}
            samples={k:[] for k in variants};expected=None
            for directory in variants.values(): run(directory,'artaxerces-bench',mode,path)
            for _ in range(args.repeats):
                order=list(variants);rng.shuffle(order)
                for variant in order:
                    sample=run(variants[variant],'artaxerces-bench',mode,path)
                    value=(sample['digest'],sample['elements'],sample['text_bytes'])
                    if expected is None: expected=value
                    if value!=expected: raise RuntimeError('Before/after event digest mismatch')
                    if sample['peak_allocated_bytes']!=profiles[variant]['peak_bytes']: raise RuntimeError('Profiling changed peak parser allocation')
                    if sample['elements']!=profiles[variant]['elements']: raise RuntimeError('Profiler element count mismatch')
                    samples[variant].append(sample)
            if profiles['before']['declarations']!=profiles['after']['declarations']: raise RuntimeError('Declaration count mismatch')
            medians={k:statistics.median(s['seconds'] for s in v) for k,v in samples.items()}
            peaks={k:p['peak_bytes'] for k,p in profiles.items()}
            retained={k:p['checkpoints']['finished']['live_bytes'] for k,p in profiles.items()}
            report['results'].append(dict(kind=kind,count=count,validation=mode,**info,profiles=profiles,samples=samples,
                peak_bytes=peaks,retained_bytes=retained,peak_reduction=1-peaks['after']/peaks['before'],
                retained_reduction=1-retained['after']/retained['before'],median_seconds=medians,speedup=medians['before']/medians['after'],
                stdev_seconds={k:statistics.stdev(s['seconds'] for s in v) for k,v in samples.items()}))
            save()
        print(kind,count,flush=True)
    report['completed']=True;save()


if __name__=='__main__':main()
