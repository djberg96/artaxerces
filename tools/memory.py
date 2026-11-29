#!/usr/bin/env python3
"""Measure isolated streaming memory as input length, identities, or grammar grow."""
import argparse
import hashlib
import platform
import json
from pathlib import Path
import subprocess
from benchmark import corpus


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--binary', type=Path, default=Path('build-release/artaxerces-bench'))
    ap.add_argument('--output', type=Path, default=Path('build-release/memory.json'))
    ap.add_argument('--sizes', default='1048576,16777216,268435456')
    args = ap.parse_args()
    binary = str(args.binary.resolve())
    versions = json.loads(subprocess.check_output([binary, '--list'], text=True))
    cache = Path('.cache/memory'); cache.mkdir(parents=True, exist_ok=True)
    results = []
    def measure(path, category, size, validation):
        expected = None
        for engine in versions:
            proc = subprocess.run([binary, engine, 'stream', validation, str(path), '--allocations'], capture_output=True, text=True, timeout=180)
            if proc.returncode: raise RuntimeError(f'{engine}/{category}/{size}: {proc.stderr}')
            result = json.loads(proc.stdout)
            if expected is None: expected = result['digest']
            if result['digest'] != expected: raise RuntimeError('Memory worker output mismatch')
            results.append(dict(category=category, size=size, input_bytes=path.stat().st_size, engine=engine, validation=validation, **result))
        print(f'{category} {size}: matching output', flush=True)
    for size in map(int, args.sizes.split(',')):
        path = cache / 'text.xml'; corpus(path, 'text', size); measure(path, 'document_length', size, 'wf')
    for count in (128, 4096, 32768):
        path = cache / 'ids.xml'
        with path.open('w') as out:
            out.write("<!DOCTYPE r [<!ELEMENT r (a*)><!ELEMENT a EMPTY><!ATTLIST a id ID #REQUIRED ref IDREF #REQUIRED>]><r>")
            for i in range(count): out.write(f"<a id='n{i}' ref='n{(i + 1) % count}'/>")
            out.write('</r>')
        measure(path, 'identity_count', count, 'dtd')
    for count in (64, 1024, 4096):
        path = cache / 'grammar.xml'
        with path.open('w') as out:
            out.write('<!DOCTYPE r [<!ELEMENT r ANY>')
            for i in range(count): out.write(f'<!ELEMENT n{i} EMPTY>')
            out.write(']><r/>')
        measure(path, 'declaration_count', count, 'dtd')
    artax = [r for r in results if r['category'] == 'document_length' and r['engine'] == 'artaxerces']
    # Source buffering and event text capacity are independent of document length.
    plateau = max(r['peak_allocated_bytes'] for r in artax) <= min(r['peak_allocated_bytes'] for r in artax) + 8192
    report = dict(versions=versions, platform=platform.platform(), source_sha256={str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in [Path('src/parser.cpp'), Path('benchmarks/worker.cpp')]}, streaming_plateau=plateau, results=results)
    args.output.parent.mkdir(parents=True, exist_ok=True); args.output.write_text(json.dumps(report, indent=2) + '\n')
    if not plateau: raise SystemExit('Artaxerces streaming allocation did not plateau')

if __name__ == '__main__': main()
