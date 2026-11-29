#!/usr/bin/env python3
"""Interleaved DOM before/after timings plus separate retained-allocation profiles."""
import argparse
import hashlib
import json
from pathlib import Path
import platform
import random
import statistics
import subprocess
import sys

from benchmark import corpus

PHASES = ('parse', 'traverse', 'serialize', 'mutation', 'destroy')


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--before', type=Path, required=True)
    ap.add_argument('--before-profiler', type=Path, required=True)
    ap.add_argument('--before-commit', required=True)
    ap.add_argument('--after', type=Path, default=Path('build-release/artaxerces-dom-bench'))
    ap.add_argument('--after-profiler', type=Path, default=Path('build-release/artaxerces-memory'))
    ap.add_argument('--output', type=Path, default=Path('build-release/dom-comparison.json'))
    ap.add_argument('--cache', type=Path, default=Path('.cache/dom-comparison'))
    ap.add_argument('--sizes', default='1024,1048576')
    ap.add_argument('--repeats', type=int, default=5)
    ap.add_argument('--seed', type=int, default=1701)
    args = ap.parse_args()
    if args.repeats < 3: ap.error('Use at least three interleaved samples')
    sizes = [int(s) for s in args.sizes.split(',')]
    if any(s <= 0 for s in sizes): ap.error('Sizes must be positive')
    args.cache.mkdir(parents=True, exist_ok=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    binaries = dict(before=args.before.resolve(), after=args.after.resolve())
    profilers = dict(before=args.before_profiler.resolve(), after=args.after_profiler.resolve())
    sha = lambda path: hashlib.sha256(path.read_bytes()).hexdigest()
    files = [*Path('src').glob('*.cpp'), *Path('src').glob('*.hpp'), *Path('include/artaxerces').glob('*.hpp'),
             Path('benchmarks/dom_worker.cpp'), Path('benchmarks/benchmark_support.hpp'),
             Path('benchmarks/memory_profile.cpp'), Path('benchmarks/allocation_tracker.hpp'),
             Path('tools/dom_compare.py'), Path('tools/benchmark.py')]
    before_files = subprocess.check_output(['git', 'ls-tree', '-r', '--name-only', args.before_commit], text=True).splitlines()
    tracked_sources = [p for p in before_files if p.startswith(('src/', 'include/artaxerces/', 'benchmarks/')) and p.endswith(('.cpp', '.hpp'))]
    report = dict(schema=1, command=sys.argv, platform=platform.platform(), machine=platform.machine(),
                  before_commit=args.before_commit, repeats=args.repeats, warmups=1, seed=args.seed,
                  binary_sha256={k: sha(p) for k, p in binaries.items()}, profiler_sha256={k: sha(p) for k, p in profilers.items()},
                  before_source_sha256={p: hashlib.sha256(subprocess.check_output(['git', 'show', f'{args.before_commit}:{p}'])).hexdigest() for p in tracked_sources},
                  after_source_sha256={str(p): sha(p) for p in sorted(files)},
                  profiler_source_sha256=sha(Path('benchmarks/memory_profile.cpp')),
                  profiler_note='The same DOM profiling source is built against each version; its DOM mode is added during this investigation.',
                  compiler_cache={}, results=[])
    for version, binary in binaries.items():
        cache = binary.parent / 'CMakeCache.txt'
        values = {}
        if cache.exists():
            for line in cache.read_text().splitlines():
                if line.startswith(('CMAKE_BUILD_TYPE:', 'CMAKE_CXX_COMPILER:', 'CMAKE_CXX_FLAGS:', 'CMAKE_CXX_FLAGS_RELEASE:')):
                    key, value = line.split('=', 1); values[key] = value
        report['compiler_cache'][version] = values
    randomizer = random.Random(args.seed)

    def run(command):
        p = subprocess.run([str(c) for c in command], capture_output=True, text=True, timeout=180)
        if p.returncode: raise RuntimeError(f'{command}: {p.stderr}')
        return json.loads(p.stdout)

    def measure(path, workload, validation, requested):
        expected = None
        samples = {v: [] for v in binaries}
        order = []

        def sample(version):
            nonlocal expected
            value = run([binaries[version], 'artaxerces', 'stream', validation, path, '--mutations=1000'])
            signature = tuple(value[k] for k in ('digest', 'elements', 'text_bytes', 'output_bytes'))
            if expected is None: expected = signature
            if signature != expected: raise RuntimeError(f'Before/after semantic mismatch: {path}/{version}')
            return value

        for v in binaries: sample(v)
        for _ in range(args.repeats):
            versions = list(binaries); randomizer.shuffle(versions); order.append(versions)
            for v in versions: samples[v].append(sample(v))
        profiles = {v: run([p, '--dom', validation, path]) for v, p in profilers.items()}
        if any(p['live_after_destruction'] for p in profiles.values()): raise RuntimeError('Profile retained storage after destruction')
        if tuple(profiles['before'][k] for k in ('nodes', 'elements', 'attributes', 'child_slots')) != tuple(profiles['after'][k] for k in ('nodes', 'elements', 'attributes', 'child_slots')):
            raise RuntimeError('Allocation profiler traversed different trees')
        phases = {}
        for phase in PHASES:
            times = {v: [s[f'{phase}_seconds'] for s in values] for v, values in samples.items()}
            medians = {v: statistics.median(t) for v, t in times.items()}
            phases[phase] = dict(median_seconds=medians, before_over_after=medians['before'] / medians['after'],
                                 stdev_seconds={v: statistics.stdev(t) for v, t in times.items()})
        retained = {v: p['checkpoints']['retained']['live_bytes'] for v, p in profiles.items()}
        report['results'].append(dict(workload=workload, validation=validation, requested_bytes=requested,
                                      bytes=path.stat().st_size, sha256=sha(path), semantic_digest=expected[0],
                                      samples=samples, sample_order=order, phases=phases, profiles=profiles,
                                      retained_bytes=retained, retained_after_over_before=retained['after'] / retained['before']))
        args.output.write_text(json.dumps(report, indent=2) + '\n')
        print(f'{workload}/{validation} {path.stat().st_size}: retained {retained["before"]} -> {retained["after"]} bytes', flush=True)

    for size in sizes:
        for workload in ('text', 'elements', 'attributes', 'namespaces', 'unicode', 'nesting', 'dtd'):
            path = args.cache / f'{workload}-{size}.xml'; corpus(path, workload, size)
            for validation in ('wf', 'dtd'): measure(path, workload, validation, size)
    # Adversarial-to-interning distributions: names or namespace URIs occur once.
    # These intentionally omit a DTD and are tested in well-formedness mode.
    for workload, item in [('unique_names', lambda n: f'<name{n:08d}/>'),
                           ('unique_uris', lambda n: f'<p:a xmlns:p="urn:unique:{n}"/>')]:
        path = args.cache / f'{workload}.xml'
        with path.open('w', encoding='utf-8') as out:
            out.write('<r>')
            for n in range(16384): out.write(item(n))
            out.write('</r>')
        measure(path, workload, 'wf', path.stat().st_size)
    report['completed'] = True
    args.output.write_text(json.dumps(report, indent=2) + '\n')


if __name__ == '__main__': main()
