#!/usr/bin/env python3
"""Separate reference count, expanded size, and callback work in entity parsing."""
import argparse
import hashlib
import json
from pathlib import Path
import platform
import statistics
import subprocess


def document(path, references, replacement_bytes, *, expanded_bytes=None, numeric=False):
    value = 'x' * replacement_bytes
    tail = 0 if expanded_bytes is None else expanded_bytes - references * replacement_bytes
    assert tail >= 0
    head = f"<!DOCTYPE r [<!ELEMENT r (#PCDATA)><!ENTITY v '{value}'>]><r>".encode()
    body = (b'&#120;' if numeric else b'&v;') * references + b'x' * tail
    data = head + body + b'</r>'
    path.write_bytes(data)
    return dict(input_bytes=len(data), references=references, replacement_bytes=replacement_bytes,
                expanded_bytes=references * replacement_bytes + tail, numeric=numeric,
                sha256=hashlib.sha256(data).hexdigest())


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--binary', type=Path, default=Path('build-release/artaxerces-bench'))
    ap.add_argument('--output', type=Path, default=Path('reports/entity-investigation.json'))
    ap.add_argument('--repeats', type=int, default=3)
    args = ap.parse_args()
    binary = str(args.binary.resolve())
    versions = json.loads(subprocess.check_output([binary, '--list'], text=True))
    if 'xerces' not in versions: raise SystemExit('This investigation requires Xerces')
    cache = Path('.cache/entity-audit'); cache.mkdir(parents=True, exist_ok=True)
    results = []
    report = dict(platform=platform.platform(), versions=versions, repeats=args.repeats, max_amplification=10000,
                  source_sha256={label: hashlib.sha256(p.read_bytes()).hexdigest() for label,p in [('benchmarks/worker.cpp',args.binary.parent/'worker.cpp' if (args.binary.parent/'worker.cpp').exists() else Path('benchmarks/worker.cpp')),('src/parser.cpp',args.binary.parent/'parser.cpp' if (args.binary.parent/'parser.cpp').exists() else Path('src/parser.cpp'))]}, results=results)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    def save(): args.output.write_text(json.dumps(report, indent=2)+'\n')
    def measure(label, metadata, path, *, mode='dtd', callbacks='digest', engines=None):
        expected = None
        for engine in engines or versions:
            samples=[]
            for _ in range(args.repeats):
                command=[binary,engine,'stream',mode,str(path),f'--callbacks={callbacks}','--max-amplification=10000']
                p=subprocess.run(command,capture_output=True,text=True,timeout=90)
                if p.returncode: raise RuntimeError(f'{command}: {p.stderr}')
                result=json.loads(p.stdout)
                if callbacks=='digest':
                    actual=(result['digest'],result['elements'],result['text_bytes'])
                    if expected is None: expected=actual
                    if actual!=expected: raise RuntimeError('Event digest mismatch')
                    if result['elements']!=1 or result['text_bytes']!=metadata['expanded_bytes']: raise RuntimeError('Incorrect expansion')
                elif callbacks!='none' and result['text_units']!=metadata['expanded_bytes']:
                    raise RuntimeError('Xerces did not consume the expected ASCII content')
                samples.append(result)
            times=[s['seconds'] for s in samples]
            results.append(dict(case=label,engine=engine,validation=mode,callbacks=callbacks,**metadata,
                                median_seconds=statistics.median(times),stdev_seconds=statistics.stdev(times) if len(times)>1 else 0,samples=samples))
            save()
        print(label,mode,callbacks,flush=True)
    # A small, independently generated reproduction of the original fixture.
    path=cache/'original.xml'
    original=b"<!DOCTYPE r [<!ELEMENT r (#PCDATA)><!ENTITY v 'some-text'>]><r>"+b'&v;'*349490+b'</r>'
    path.write_bytes(original)
    metadata=dict(input_bytes=len(original),references=349490,replacement_bytes=9,expanded_bytes=3145410,numeric=False,sha256=hashlib.sha256(original).hexdigest())
    measure('original',metadata,path)
    measure('original',metadata,path,mode='wf')
    for work in ('transcode','count','none'):
        measure('original',metadata,path,callbacks=work,engines=['xerces'])
    measure('original',metadata,path,mode='wf',callbacks='none',engines=['xerces'])
    for references in (1024,8192,65536,349490):
        path=cache/f'references-{references}.xml'
        measure('reference_scaling',document(path,references,9),path)
    expanded=3145410
    for references in (0,1024,8192,65536,349490):
        path=cache/f'fixed-output-{references}.xml'
        width=expanded//references if references else 1
        measure('fixed_expanded_size',document(path,references,width,expanded_bytes=expanded),path)
    for width in (1,9,128,1024):
        path=cache/f'payload-{width}.xml'
        measure('replacement_scaling',document(path,8192,width),path)
    path=cache/'numeric.xml'
    measure('numeric_control',document(path,349490,1,numeric=True),path)
    report['completed']=True;save()

if __name__=='__main__':main()
