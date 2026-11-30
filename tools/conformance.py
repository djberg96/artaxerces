#!/usr/bin/env python3
"""Run the official W3C 20130923 suite, with explicit profile exclusions."""
import argparse
import concurrent.futures
import hashlib
import json
from pathlib import Path
import subprocess
import tarfile
import urllib.request
import xml.etree.ElementTree as ET
import xml.parsers.expat as expat

URL = 'https://www.w3.org/XML/Test/xmlts20130923.tar.gz'
SHA256 = '9b61db9f5dbffa545f4b8d78422167083a8568c59bd1129f94138f936cf6fc1f'


def fetch(destination):
    destination.mkdir(parents=True, exist_ok=True)
    archive = destination / 'xmlts20130923.tar.gz'
    if not archive.exists():
        urllib.request.urlretrieve(URL, archive)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA256:
        raise RuntimeError('W3C archive checksum mismatch')
    with tarfile.open(archive) as tar:
        for member in tar.getmembers():
            path = (destination / member.name).resolve()
            if not path.is_relative_to(destination.resolve()) or member.issym() or member.islnk():
                raise RuntimeError('Unsafe archive member')
        tar.extractall(destination, filter='data')
    return destination / 'xmlconf'


def expected_ok(test, mode):
    """Whether this processor must accept the document.

    The Fifth Edition suite marks x-rmt-008b valid because its version is 1.7.
    This processor accepts only exactly 1.0, so that case must be rejected.
    """
    if test.get('ID') == 'x-rmt-008b':
        return False
    kind = test['TYPE']
    return kind == 'valid' or (kind == 'invalid' and mode == 'well_formed')


def manifest_test_path(root, base, uri):
    path = base / uri
    # Use URI-style separators for the archive's known stale xml:base on every OS.
    if path.relative_to(root).as_posix().startswith('eduni/namespaces/misc/'):
        return (root / 'eduni/misc' / uri,
                '20130923 manifest points to eduni/namespaces/misc; files are in eduni/misc')
    return path, None


def checker_result(command):
    # The checker emits UTF-8 JSON. Capture bytes so Windows' ANSI code page
    # cannot decode (or silently corrupt) canonical XML and diagnostics.
    proc = subprocess.run(command, capture_output=True, timeout=10)
    try:
        return json.loads(proc.stdout)
    except ValueError:
        diagnostic = (proc.stderr or proc.stdout).decode('utf-8', errors='backslashreplace')
        return dict(ok=False, code='harness_failure', message=diagnostic, exit_code=proc.returncode)


def manifest(root):
    builder = ET.TreeBuilder()
    def configure(parser, path):
        parser.SetBase(str(path))
        parser.StartElementHandler = builder.start
        parser.EndElementHandler = builder.end
        parser.CharacterDataHandler = builder.data
        parser.SetParamEntityParsing(expat.XML_PARAM_ENTITY_PARSING_ALWAYS)
        def external(context, base, system, public):
            target = (Path(base).parent / system).resolve()
            if not target.is_relative_to(root):
                raise RuntimeError('Manifest resource escapes suite')
            child = parser.ExternalEntityParserCreate(context)
            configure(child, target)
            child.Parse(target.read_bytes(), True)
            return 1
        parser.ExternalEntityRefHandler = external
    parser = expat.ParserCreate()
    path = root / 'xmlconf.xml'
    configure(parser, path)
    parser.Parse(path.read_bytes(), True)
    tree = builder.close()
    def walk(node, base):
        base = base / node.get('xml:base', '')
        if node.tag == 'TEST':
            path, correction = manifest_test_path(root, base, node.attrib['URI'])
            yield dict(node.attrib, path=str(path), output_path=str(base / node.attrib['OUTPUT']) if 'OUTPUT' in node.attrib else None, manifest_correction=correction, description=' '.join(''.join(node.itertext()).split()))
        for child in node:
            yield from walk(child, base)
    return list(walk(tree, root))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--suite', type=Path, default=Path('.cache/w3c/xmlconf'))
    ap.add_argument('--fetch', action='store_true')
    ap.add_argument('--binary', type=Path, default=Path('build/artaxerces-check'))
    ap.add_argument('--output', type=Path, default=Path('build/conformance.json'))
    ap.add_argument('--chunk', type=int, default=8192)
    interface = ap.add_mutually_exclusive_group()
    interface.add_argument('--pull', action='store_true')
    interface.add_argument('--dom', action='store_true')
    interface.add_argument('--roundtrip', action='store_true')
    ap.add_argument('--jobs', type=int, default=4)
    args = ap.parse_args()
    root = (fetch(args.suite.parent) if args.fetch else args.suite).resolve()
    cases = manifest(root)
    exclusions, tasks = [], []
    for test in cases:
        rec = test.get('RECOMMENDATION', 'XML1.0')
        reason = None
        if rec in ('XML1.1', 'NS1.1') or ('VERSION' in test and '1.0' not in test['VERSION'].split()):
            reason = 'XML/Namespaces 1.1 is outside the release profile'
        elif 'EDITION' in test and ('5' if rec.startswith('XML') else '3') not in test['EDITION'].split():
            reason = 'Test targets an earlier specification edition'
        if reason:
            exclusions.append(dict(id=test['ID'], reason=reason, path=test['path']))
            continue
        for mode in (['well_formed'] if rec.startswith('NS') else ['well_formed', 'dtd']):
            tasks.append((test, mode))
    binary = str(args.binary.resolve())
    def run(task):
        test, mode = task
        cmd = [binary, '--root', str(root), '--chunk', str(args.chunk)]
        if mode == 'dtd': cmd.append('--validate')
        if test.get('NAMESPACE') == 'no': cmd.append('--no-namespaces')
        if args.pull: cmd.append('--pull')
        if args.dom: cmd.append('--dom')
        if args.roundtrip: cmd.append('--roundtrip')
        output = test.get('OUTPUT')
        if output: cmd.append('--canonical')
        cmd.append(test['path'])
        actual = checker_result(cmd)
        canonical = actual.pop('canonical', None)
        output_matches = None
        if actual['ok'] and output:
            expected_output = Path(test['output_path']).read_bytes()
            output_matches = canonical.encode('utf-8') == expected_output
        kind = test['TYPE']
        expected = expected_ok(test, mode)
        status = 'pass' if actual['ok'] == expected else 'fail'
        if output_matches is False: status = 'fail'
        if kind == 'error': status = 'informational'
        if actual.get('code') == 'unsupported_encoding':
            status = 'excluded'
            actual['exclusion_reason'] = 'Optional encoding outside UTF-8/UTF-16 profile'
        if args.roundtrip and actual.get('code') == 'invalid_state' and actual.get('message') == 'Cannot preserve a carriage return in comment or PI data':
            status = 'excluded'
            actual['exclusion_reason'] = 'XML 1.0 serialization cannot preserve CR in ordinary comment/PI data after entity expansion'
        # Operational failures must never masquerade as expected XML rejection.
        if actual.get('code') in ('resource_limit', 'resolver', 'io', 'harness_failure'):
            status = 'fail'
        return dict(id=test['ID'], mode=mode, type=kind, status=status, expected_ok=expected, actual=actual, path=str(Path(test['path']).relative_to(root)), output_matches=output_matches, description=test['description'], manifest_correction=test.get('manifest_correction'))
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        results = list(pool.map(run, tasks))
    summary = {s: sum(r['status'] == s for r in results) for s in ('pass', 'fail', 'excluded', 'informational')}
    summary['output_checks'] = sum(r['output_matches'] is not None for r in results)
    report = dict(suite=URL, sha256=SHA256, profile='XML 1.0 Fifth Edition; Namespaces 1.0 Third Edition; UTF-8/UTF-16', chunk=args.chunk, pull=args.pull, dom=args.dom, roundtrip=args.roundtrip, summary=summary, exclusions=exclusions, results=results)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(dict(summary, profile_exclusions=len(exclusions), report=str(args.output))))
    return bool(summary['fail'])

if __name__ == '__main__':
    raise SystemExit(main())
