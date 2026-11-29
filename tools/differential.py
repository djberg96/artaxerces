#!/usr/bin/env python3
"""Compare recognition and normalized event digests on seeded XML mutations."""
import argparse
import json
from pathlib import Path
import random
import subprocess


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--binary', type=Path, default=Path('build-release/artaxerces-bench'))
    ap.add_argument('--cases', type=int, default=200)
    ap.add_argument('--seed', type=int, default=1701)
    ap.add_argument('--output', type=Path, default=Path('build-release/differential.json'))
    args = ap.parse_args()
    binary = str(args.binary.resolve())
    versions = json.loads(subprocess.check_output([binary, '--list'], text=True))
    if not any(engine in versions for engine in ('libxml2', 'xerces')):
        raise SystemExit('Install libxml2 or Xerces development files to run differential tests')
    fixtures = [
        b"<!DOCTYPE r [<!ELEMENT r (a*)><!ELEMENT a (#PCDATA)><!ATTLIST a x CDATA 'default'>]><r><a x='&lt;&#9;&amp;'>one</a><a/></r>",
        b"<!DOCTYPE r [<!ELEMENT r (#PCDATA)><!ENTITY word 'hello &amp; goodbye'>]><r>&word;<![CDATA[more text]]>]]&gt;</r>",
        "<!DOCTYPE r [<!ELEMENT r (p:a*)><!ELEMENT p:a EMPTY><!ATTLIST r xmlns:p CDATA #REQUIRED><!ATTLIST p:a x CDATA #IMPLIED>]><r xmlns:p='urn:p'><p:a x='é漢字😀'/></r>".encode(),
        b"<!DOCTYPE r [<!ELEMENT r (a*)><!ELEMENT a EMPTY><!ATTLIST a id ID #IMPLIED ref IDREF #IMPLIED>]><r><a ref='later'/><a id='later'/></r>",
    ]
    rng = random.Random(args.seed)
    cases = list(fixtures)
    alphabet = b'<>/&;\'"[]()#?= abcxyz012\t\n\x00\xff'
    while len(cases) < args.cases:
        value = bytearray(rng.choice(fixtures))
        for _ in range(rng.randint(1, 3)):
            where = rng.randrange(len(value))
            action = rng.randrange(3)
            if action == 0: del value[where:where + rng.randint(1, 4)]
            elif action == 1: value[where:where] = bytes([rng.choice(alphabet)])
            else: value[where] = rng.choice(alphabet)
        cases.append(bytes(value))
    directory = args.output.parent / 'differential-cases'; directory.mkdir(parents=True, exist_ok=True)
    results = []
    for index, data in enumerate(cases):
        path = directory / f'{index:04d}.xml'; path.write_bytes(data)
        for mode in ('wf', 'dtd'):
            observations = {}
            for engine in versions:
                proc = subprocess.run([binary, engine, 'stream', mode, str(path)], text=True, capture_output=True, timeout=10)
                if proc.returncode == 0:
                    result = json.loads(proc.stdout)
                    observations[engine] = dict(ok=True, digest=result['digest'], elements=result['elements'], text_bytes=result['text_bytes'])
                else: observations[engine] = dict(ok=False, diagnostic=proc.stderr.strip())
            equivalent = {(o['ok'], o.get('digest'), o.get('elements'), o.get('text_bytes')) for o in observations.values()}
            results.append(dict(case=index, mode=mode, match=len(equivalent) == 1, observations=observations))
    failures = [r for r in results if not r['match']]
    # Preserve an independently adjudicated Xerces permissiveness difference.
    # XML production [53] requires S before every AttDef; #IMPLIEDxref lacks it.
    adjudicated = []
    for result in failures:
        data = cases[result['case']]
        if result['mode'] == 'wf' and b'#IMPLIEDxref' in data and not result['observations']['artaxerces']['ok'] and result['observations'].get('xerces', {}).get('ok'):
            result['adjudication'] = 'Reject: missing whitespace before AttDef, XML 1.0 production [53] https://www.w3.org/TR/xml/#NT-AttDef'
            adjudicated.append(result)
    unexplained = [r for r in failures if 'adjudication' not in r]
    report = dict(seed=args.seed, versions=versions, cases=len(cases), comparisons=len(results), mismatches=len(failures), adjudicated=len(adjudicated), unexplained=len(unexplained), results=results)
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps({k: v for k, v in report.items() if k != 'results'}))
    return bool(unexplained)

if __name__ == '__main__': raise SystemExit(main())
