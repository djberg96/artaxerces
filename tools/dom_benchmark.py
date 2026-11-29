#!/usr/bin/env python3
"""Compare owning DOMs, UTF-8 writers, and a bounded edit batch in fresh processes."""
import argparse
import hashlib
import json
import platform
from pathlib import Path
import random
import statistics
import subprocess
import sys
from xml.parsers import expat

from benchmark import WORKLOADS, corpus

PHASES = ('parse', 'traverse', 'serialize', 'mutation', 'destroy')


def reference_digest(path):
    """Independent, bounded-memory semantic check, outside measurement workers."""
    digest = hashlib.sha256()
    state = dict(depth=0, dtd=False, text=None, text_bytes=0)
    parser = expat.ParserCreate(namespace_separator='|')
    parser.specified_attributes = False
    parser.SetParamEntityParsing(expat.XML_PARAM_ENTITY_PARSING_ALWAYS)

    def flush_text():
        if state['text'] is not None:
            digest.update(b'T' + str(state['text_bytes']).encode() + b':' + state['text'].digest())
            state['text'] = None
            state['text_bytes'] = 0

    def event(kind, *fields):
        flush_text()
        digest.update(kind.encode())
        for field in fields:
            value = field.encode('utf-8')
            digest.update(str(len(value)).encode() + b':' + value)

    def start(name, attrs):
        event('S', name, str(len(attrs)))
        for name, value in sorted(attrs.items()): event('A', name, value)
        state['depth'] += 1

    def end(name):
        event('E', name)
        state['depth'] -= 1

    def text(value):
        if not value or state['dtd'] or not state['depth']: return
        if state['text'] is None: state['text'] = hashlib.sha256()
        value = value.encode('utf-8')
        state['text'].update(value)
        state['text_bytes'] += len(value)

    def external(*_):
        raise ValueError('External resources are outside the benchmark corpus')

    parser.StartElementHandler, parser.EndElementHandler, parser.CharacterDataHandler = start, end, text
    parser.CommentHandler = lambda value: None if state['dtd'] else event('C', value)
    parser.ProcessingInstructionHandler = lambda name, value: None if state['dtd'] else event('P', name, value)
    parser.StartDoctypeDeclHandler = lambda *_: state.update(dtd=True)
    parser.EndDoctypeDeclHandler = lambda: state.update(dtd=False)
    parser.ExternalEntityRefHandler = external
    with path.open('rb') as source: parser.ParseFile(source)
    flush_text()
    return digest.hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--binary', type=Path, default=Path('build-release/artaxerces-dom-bench'))
    ap.add_argument('--output', type=Path, default=Path('build-release/dom-benchmark.json'))
    ap.add_argument('--cache', type=Path, default=Path('.cache/dom-benchmarks'))
    ap.add_argument('--sizes', default='1024,1048576')
    ap.add_argument('--workloads', default='text,elements,attributes,namespaces,unicode,nesting,dtd')
    ap.add_argument('--engines', default='')
    ap.add_argument('--modes', default='stream')
    ap.add_argument('--validation', default='wf,dtd')
    ap.add_argument('--repeats', type=int, default=5)
    ap.add_argument('--warmups', type=int, default=1)
    ap.add_argument('--mutations', type=int, default=1000)
    ap.add_argument('--seed', type=int, default=1701)
    args = ap.parse_args()
    if args.repeats < 2 or args.warmups < 1: ap.error('Use at least two samples and one warmup')
    if args.mutations < 0 or args.mutations > 1000000: ap.error('Use 0..1000000 mutation batches')
    sizes = [int(size) for size in args.sizes.split(',')]
    if any(size <= 0 for size in sizes): ap.error('Sizes must be positive')
    workloads, modes, validations = args.workloads.split(','), args.modes.split(','), args.validation.split(',')
    if any(w not in WORKLOADS for w in workloads): ap.error('Unknown workload')
    if any(m not in ('stream', 'resident') for m in modes): ap.error('Unknown input mode')
    if any(v not in ('wf', 'dtd') for v in validations): ap.error('Unknown validation mode')
    binary = str(args.binary.resolve())
    versions = json.loads(subprocess.check_output([binary, '--list'], text=True))
    engines = args.engines.split(',') if args.engines else list(versions)
    if any(engine not in versions for engine in engines): ap.error('Requested engine unavailable; inspect the worker --list')
    args.cache.mkdir(parents=True, exist_ok=True)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    files = [*Path('src').glob('*.cpp'), *Path('src').glob('*.hpp'), *Path('include/artaxerces').glob('*.hpp'),
             Path('benchmarks/dom_worker.cpp'), Path('benchmarks/benchmark_support.hpp'),
             Path('benchmarks/allocation_tracker.hpp'), Path('tools/dom_benchmark.py'), Path('tools/benchmark.py')]
    report = dict(schema=1, versions=versions, platform=platform.platform(), machine=platform.machine(),
                  command=sys.argv, seed=args.seed, warmups=args.warmups, repeats=args.repeats,
                  mutation_batches=args.mutations, expat_version=expat.EXPAT_VERSION,
                  compiler_cache={}, binary_sha256=hashlib.sha256(Path(binary).read_bytes()).hexdigest(),
                  results=[], corpora=[], sample_order=[],
                  rss_measurement='native_process_high_water_marks', allocation_measurement='separate_instrumented_process',
                  source_sha256={str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(files)})
    cache = args.binary.parent / 'CMakeCache.txt'
    if cache.exists():
        for line in cache.read_text().splitlines():
            if line.startswith(('CMAKE_BUILD_TYPE:', 'CMAKE_CXX_COMPILER:', 'CMAKE_CXX_FLAGS:', 'CMAKE_CXX_FLAGS_RELEASE:')):
                key, value = line.split('=', 1); report['compiler_cache'][key] = value
    compiler = report['compiler_cache'].get('CMAKE_CXX_COMPILER:FILEPATH')
    if compiler:
        proc = subprocess.run([compiler, '--version'], capture_output=True, text=True, timeout=10)
        report['compiler_version'] = (proc.stdout + proc.stderr).strip()

    def save(): args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')

    def worker(engine, mode, validation, path, *, allocations=False, output=None):
        command = [binary, engine, mode, validation, str(path), f'--mutations={args.mutations}']
        if allocations: command.append('--allocations')
        if output: command.append(f'--output={output}')
        proc = subprocess.run(command, text=True, capture_output=True, timeout=180)
        if proc.returncode: raise RuntimeError(f'{command}: {proc.stderr}')
        result = json.loads(proc.stdout)
        counters = ('live_after_parse_bytes', 'peak_parse_allocated_bytes', 'peak_serialize_allocated_bytes',
                    'live_after_mutation_bytes', 'peak_allocated_bytes', 'allocations')
        if result['allocation_instrumented']:
            if not all(isinstance(result[k], int) and result[k] > 0 for k in counters): raise RuntimeError('Invalid allocation counters')
            if result['peak_parse_allocated_bytes'] < result['live_after_parse_bytes']: raise RuntimeError('Invalid parse allocation peak')
        elif any(result[k] is not None for k in counters): raise RuntimeError('Unavailable counters must be null')
        return result

    # Ensure the independent oracle detects data loss rather than merely
    # agreeing on repeated output from the same serializer.
    control = args.cache / 'oracle-control.xml'
    original = "<!--comment--><?work data?><r xmlns:p='urn:p' a='one'><p:x/>text</r>"
    control.write_text(original, encoding='utf-8'); expected_control = reference_digest(control)
    for old, new in [('comment', 'changed'), ('work data', 'work changed'), ("a='one'", "a='two'"),
                     ('>text<', '>changed<'), ('urn:p', 'urn:other'), ('p:x', 'p:y')]:
        control.write_text(original.replace(old, new), encoding='utf-8')
        if reference_digest(control) == expected_control: raise RuntimeError(f'Reference oracle missed {old}')
    control.write_text('<r>a<![CDATA[b]]>&amp;</r>', encoding='utf-8'); expected_control = reference_digest(control)
    control.write_text('<r>ab&amp;</r>', encoding='utf-8')
    if reference_digest(control) != expected_control: raise RuntimeError('Reference oracle treats text fragmentation as content')
    report['oracle_controls_passed'] = 7

    # Include independent content checks beyond the generated timing fixtures.
    selftest = args.cache / 'selftest.xml'
    for document, valid in [
        ('<!DOCTYPE r [<!ELEMENT r EMPTY>]><r/>', True),
        ('<!DOCTYPE r [<!ELEMENT x EMPTY>]><r/>', False),
        ("<!DOCTYPE r [<!ELEMENT r EMPTY><!ATTLIST r ref IDREF #REQUIRED>]><r ref='missing'/>", False),
    ]:
        selftest.write_text(document, encoding='utf-8')
        for engine in engines:
            for instrumented in (False, True):
                command = [binary, engine, 'stream', 'dtd', str(selftest)] + (['--allocations'] if instrumented else [])
                proc = subprocess.run(command, capture_output=True, text=True, timeout=10)
                if proc.returncode not in (0, 1): raise RuntimeError(f'{engine} adapter crashed during self-test: {proc.returncode}')
                if (proc.returncode == 0) != valid: raise RuntimeError(f'{engine} failed DTD adapter self-test')
    selftest.write_text("<!--c--><?work data?><r xmlns:p='urn:p' a='&lt;&amp;&#9;&#13;'>é<![CDATA[<&]]><p:x/></r>", encoding='utf-8')
    for engine in engines:
        output = args.cache / f'selftest-{engine}.xml'
        worker(engine, 'stream', 'wf', selftest, output=output)
        if reference_digest(selftest) != reference_digest(output): raise RuntimeError(f'{engine} failed serializer adapter self-test')
    report['adapter_selftests_passed'] = True
    randomizer = random.Random(args.seed)
    for size in sizes:
        for workload in workloads:
            path = args.cache / f'{workload}-{size}.xml'
            metadata = dict(workload=workload, requested_bytes=size, **corpus(path, workload, size))
            report['corpora'].append(metadata)
            independent = reference_digest(path)
            expected = None
            for validation in validations:
                for mode in modes:
                    samples = {engine: [] for engine in engines}
                    outputs = {}
                    for engine in engines:
                        # A separate correctness run writes the complete output;
                        # timing workers use only a counting sink, with no file IO.
                        output = args.cache / f'verify-{engine}.xml'
                        verification = worker(engine, mode, validation, path, output=output)
                        if reference_digest(output) != independent: raise RuntimeError(f'{engine} serialized different XML content: {path}')
                        outputs[engine] = dict(bytes=output.stat().st_size, sha256=hashlib.sha256(output.read_bytes()).hexdigest(), expat_semantic_sha256=independent)
                        output.unlink()
                        value = tuple(verification[k] for k in ('digest', 'elements', 'text_bytes'))
                        if expected is None: expected = value
                        if value != expected: raise RuntimeError(f'DOM semantic mismatch for {engine}/{workload}/{validation}/{mode}')
                        for _ in range(args.warmups):
                            warm = worker(engine, mode, validation, path)
                            if tuple(warm[k] for k in ('digest', 'elements', 'text_bytes')) != expected: raise RuntimeError('Warmup semantic mismatch')
                    for repetition in range(args.repeats):
                        order = engines.copy(); randomizer.shuffle(order)
                        report['sample_order'].append(dict(workload=workload, size=size, validation=validation, mode=mode, repetition=repetition, engines=order))
                        for engine in order:
                            sample = worker(engine, mode, validation, path)
                            if tuple(sample[k] for k in ('digest', 'elements', 'text_bytes')) != expected: raise RuntimeError('Timing semantic mismatch')
                            samples[engine].append(sample)
                    for engine in engines:
                        allocation = worker(engine, mode, validation, path, allocations=True)
                        if tuple(allocation[k] for k in ('digest', 'elements', 'text_bytes')) != expected: raise RuntimeError('Instrumentation changed DOM content')
                        if any(sample['output_bytes'] != outputs[engine]['bytes'] for sample in [*samples[engine], allocation]): raise RuntimeError('Output byte count changed')
                        phases = {}
                        for phase in PHASES:
                            times = [sample[f'{phase}_seconds'] for sample in samples[engine]]
                            median = statistics.median(times)
                            phases[phase] = dict(median_seconds=median, stdev_seconds=statistics.stdev(times), min_seconds=min(times), max_seconds=max(times))
                            if phase in ('parse', 'traverse', 'serialize'):
                                phases[phase]['input_mib_per_second'] = metadata['bytes'] / median / 1048576
                            if phase == 'serialize': phases[phase]['output_mib_per_second'] = outputs[engine]['bytes'] / median / 1048576
                            if phase == 'mutation' and args.mutations: phases[phase]['batches_per_second'] = args.mutations / median
                        report['results'].append(dict(engine=engine, api='dom', mode=mode, validation=validation,
                                                      **metadata, phases=phases, serialized_output=outputs[engine],
                                                      samples=samples[engine], allocation_sample=allocation))
                        save()
            print(f'{workload} {metadata["bytes"]} bytes: matching DOMs and Expat-verified output for {len(engines)} engines', flush=True)
    report['completed'] = True; save()


if __name__ == '__main__': main()
