#!/usr/bin/env python3
"""Deterministic XML corpora and isolated-process speed/allocation/RSS comparisons."""
import argparse
import hashlib
import json
from pathlib import Path
import platform
import os
import statistics
import subprocess
import time

WORKLOADS = {
 'text': ('<!ELEMENT r (#PCDATA)>', '<r>', 'abcdefghijklmnopqrstuvwxyz0123456789 ' * 16, '</r>'),
 'elements': ('<!ELEMENT r (a*)><!ELEMENT a EMPTY>', '<r>', '<a/>', '</r>'),
 'attributes': ("<!ELEMENT r (a*)><!ELEMENT a EMPTY><!ATTLIST a x CDATA #REQUIRED y NMTOKENS 'default value'>", '<r>', "<a x='one &amp; two'/>", '</r>'),
 'namespaces': ("<!ELEMENT r (p:a*)><!ELEMENT p:a EMPTY><!ATTLIST r xmlns CDATA #IMPLIED xmlns:p CDATA #REQUIRED><!ATTLIST p:a p:x CDATA #REQUIRED>", "<r xmlns='urn:r' xmlns:p='urn:p'>", "<p:a p:x='hello'/>", '</r>'),
 'unicode': ('<!ELEMENT r (#PCDATA)>', '<r>', 'é漢字😀é\r\n&#x9;&amp;', '</r>'),
 'nesting': ('<!ELEMENT r (a*)><!ELEMENT a (a|b)*><!ELEMENT b EMPTY>', '<r>', '<a>' * 32 + '<b/>' + '</a>' * 32, '</r>'),
 'entities': ("<!ELEMENT r (#PCDATA)><!ENTITY v 'some-text'>", '<r>', '&v;', '</r>'),
 'dtd': ("<!ELEMENT r (a,b?)*><!ELEMENT a (#PCDATA)><!ELEMENT b EMPTY><!ATTLIST a kind (x|y) 'x'>", '<r>', "<a kind='y'>hello</a><b/>", '</r>'),
}


def corpus(path, workload, target):
    dtd, start, item, end = WORKLOADS[workload]
    prefix = ("<?xml version='1.0' encoding='UTF-8'?><!DOCTYPE r [" + dtd + ']>' + start).encode()
    item, suffix = item.encode(), end.encode()
    repetitions = max(1, (target - len(prefix) - len(suffix)) // len(item))
    digest = hashlib.sha256()
    with path.open('wb') as out:
        def write(value): out.write(value); digest.update(value)
        write(prefix)
        block = item * min(repetitions, max(1, 65536 // len(item)))
        count = len(block) // len(item)
        while repetitions >= count:
            write(block); repetitions -= count
        write(item * repetitions); write(suffix)
    return dict(bytes=path.stat().st_size, sha256=digest.hexdigest())


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--binary', type=Path, default=Path('build-release/artaxerces-bench'))
    ap.add_argument('--output', type=Path, default=Path('build-release/benchmark.json'))
    ap.add_argument('--cache', type=Path, default=Path('.cache/benchmarks'))
    ap.add_argument('--sizes', default='1024,65536,1048576,16777216,268435456')
    ap.add_argument('--workloads', default=','.join(WORKLOADS))
    ap.add_argument('--modes', default='stream,resident')
    ap.add_argument('--validation', default='wf,dtd')
    ap.add_argument('--engines', default='')
    ap.add_argument('--repeats', type=int, default=5)
    ap.add_argument('--warmups', type=int, default=1)
    args = ap.parse_args()
    if args.repeats < 2 or args.warmups < 1: ap.error('Use at least two samples and one warmup')
    binary = str(args.binary.resolve())
    versions = json.loads(subprocess.check_output([binary, '--list'], text=True))
    engines = args.engines.split(',') if args.engines else list(versions)
    if any(engine not in versions for engine in engines): ap.error('Requested engine is not available; check --list on the benchmark binary')
    args.cache.mkdir(parents=True, exist_ok=True)
    results, corpora = [], []
    report = dict(versions=versions, platform=platform.platform(), machine=platform.machine(), processor=platform.processor(), compiler_cache={}, warmups=args.warmups, repeats=args.repeats, command=' '.join(__import__('sys').argv), results=results, corpora=corpora, source_sha256={str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in [Path('src/parser.cpp'), Path('include/artaxerces/parser.hpp'), Path('src/budget.hpp'), Path('benchmarks/worker.cpp'), Path('benchmarks/allocation_tracker.hpp'), Path('benchmarks/benchmark_support.hpp')]})
    cache = args.binary.parent / 'CMakeCache.txt'
    if cache.exists():
        for line in cache.read_text().splitlines():
            if line.startswith(('CMAKE_BUILD_TYPE:', 'CMAKE_CXX_COMPILER:', 'CMAKE_CXX_FLAGS:', 'CMAKE_CXX_FLAGS_RELEASE:')):
                key, value = line.split('=', 1); report['compiler_cache'][key] = value
    report['logical_cpus'] = os.cpu_count()
    compiler = report['compiler_cache'].get('CMAKE_CXX_COMPILER:FILEPATH')
    if compiler:
        proc = subprocess.run([compiler, '--version'], capture_output=True, text=True)
        report['compiler_version'] = (proc.stdout + proc.stderr).strip()
    if platform.system() == 'Darwin':
        proc = subprocess.run(['sysctl', '-n', 'machdep.cpu.brand_string'], capture_output=True, text=True)
        report['cpu_brand'] = proc.stdout.strip() if proc.returncode == 0 else 'unavailable (restricted host metadata)'
    args.output.parent.mkdir(parents=True, exist_ok=True)
    def save(): args.output.write_text(json.dumps(report, indent=2) + '\n')
    def worker(engine, mode, validation, path, allocations=False):
        cmd = [binary, engine, mode, validation, str(path)] + (['--allocations'] if allocations else [])
        proc = subprocess.run(cmd, text=True, capture_output=True, timeout=180)
        if proc.returncode: raise RuntimeError(f'{cmd}: {proc.stderr}')
        return json.loads(proc.stdout)
    # Verify that every comparison adapter actually performs DTD validation.
    selftest = args.cache / 'adapter-selftest.xml'
    for document, valid in [
        ("<!DOCTYPE r [<!ELEMENT r EMPTY>]><r/>", True),
        ("<!DOCTYPE r [<!ELEMENT x EMPTY>]><r/>", False),
        ("<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r ref IDREF #REQUIRED>]><r ref='missing'/>", False),
    ]:
        selftest.write_text(document)
        for engine in engines:
            proc = subprocess.run([binary, engine, 'stream', 'dtd', str(selftest)], capture_output=True, text=True, timeout=10)
            if proc.returncode not in (0, 1): raise RuntimeError(f'{engine} adapter crashed during self-test: {proc.returncode}')
            if (proc.returncode == 0) != valid: raise RuntimeError(f'{engine} failed comparison adapter self-test')
    report['adapter_selftests_passed'] = True
    for size in map(int, args.sizes.split(',')):
        for workload in args.workloads.split(','):
            path = args.cache / f'{workload}-{size}.xml'
            metadata = dict(workload=workload, requested_bytes=size, **corpus(path, workload, size)); corpora.append(metadata)
            expected = None
            for validation in args.validation.split(','):
                for mode in args.modes.split(','):
                    for engine in engines:
                        for _ in range(args.warmups):
                            warm = worker(engine, mode, validation, path)
                            value = (warm['digest'], warm['elements'], warm['text_bytes'])
                            if expected is None: expected = value
                            if value != expected: raise RuntimeError(f'Semantic mismatch for {path}: {engine}/{mode}/{validation}: {value} != {expected}')
                        samples = [worker(engine, mode, validation, path) for _ in range(args.repeats)]
                        if any((s['digest'], s['elements'], s['text_bytes']) != expected for s in samples): raise RuntimeError('Semantic mismatch during timing')
                        instrumented = worker(engine, mode, validation, path, True)
                        if (instrumented['digest'], instrumented['elements'], instrumented['text_bytes']) != expected: raise RuntimeError('Instrumentation changed output')
                        times = [s['seconds'] for s in samples]; median = statistics.median(times)
                        results.append(dict(engine=engine, api=samples[0].get('api', 'unspecified'), mode=mode, validation=validation, workload=workload, bytes=metadata['bytes'], sha256=metadata['sha256'], median_seconds=median, median_mib_per_second=metadata['bytes'] / median / 1048576, stdev_seconds=statistics.stdev(times), min_seconds=min(times), max_seconds=max(times), samples=samples, allocation_sample=instrumented))
                        save()
            print(f'{workload} {metadata["bytes"]} bytes: matching output across {len(engines)} engines', flush=True)
    report['completed'] = True; save()

if __name__ == '__main__': main()
