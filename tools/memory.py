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
    ap.add_argument('--engines', default='', help='Comma-separated adapters; defaults to all available adapters')
    args = ap.parse_args()
    binary = str(args.binary.resolve())
    versions = json.loads(subprocess.check_output([binary, '--list'], text=True))
    engines = args.engines.split(',') if args.engines else list(versions)
    if any(engine not in versions for engine in engines): ap.error('Requested engine is not available; check --list on the benchmark binary')
    cache = Path('.cache/memory'); cache.mkdir(parents=True, exist_ok=True)
    results = []
    def measure(path, category, size, validation):
        expected = None
        for engine in engines:
            samples = []
            for instrumented in (False, True):
                command = [binary, engine, 'stream', validation, str(path)]
                if instrumented: command.append('--allocations')
                proc = subprocess.run(command, capture_output=True, text=True, timeout=180)
                if proc.returncode: raise RuntimeError(f'{engine}/{category}/{size}: {proc.stderr}')
                result = json.loads(proc.stdout)
                value = (result['digest'], result['elements'], result['text_bytes'])
                if expected is None: expected = value
                if value != expected: raise RuntimeError('Memory worker output mismatch')
                samples.append(result)
            native, allocation = samples
            # RSS and elapsed time come from a process without allocator hooks.
            # Preserve the instrumented sample, including its separate RSS.
            results.append(dict(native, category=category, size=size, input_bytes=path.stat().st_size, engine=engine, validation=validation,
                                allocation_sample=allocation,
                                peak_allocated_bytes=allocation['peak_allocated_bytes'], allocations=allocation['allocations']))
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
    # Source buffering and event text capacity are independent of document length.
    plateaus = {}
    for engine in ('artaxerces', 'artaxerces-pull'):
        values = [r['peak_allocated_bytes'] for r in results if r['category'] == 'document_length' and r['engine'] == engine]
        if values: plateaus[engine] = max(values) <= min(values) + 8192
    plateau = all(plateaus.values()) if plateaus else None
    report = dict(versions=versions, platform=platform.platform(), rss_measurement='without_allocator_hooks',
                  allocation_measurement='separate_instrumented_process',
                  source_sha256={str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in [Path('src/parser.cpp'), Path('include/artaxerces/parser.hpp'), Path('src/budget.hpp'), Path('benchmarks/worker.cpp'), Path('benchmarks/allocation_tracker.hpp'), Path('benchmarks/benchmark_support.hpp')]},
                  streaming_plateau=plateau, streaming_plateaus=plateaus, results=results)
    args.output.parent.mkdir(parents=True, exist_ok=True); args.output.write_text(json.dumps(report, indent=2) + '\n')
    if plateau is False: raise SystemExit('Artaxerces streaming allocation did not plateau')

if __name__ == '__main__': main()
