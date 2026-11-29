#!/usr/bin/env python3
"""Independently compare original and serialized XML using Python's Expat."""
import argparse
import json
from pathlib import Path
import subprocess
from xml.parsers import expat


def encoded(text, encoding):
    if encoding == 'utf8': return text.encode('utf-8')
    if encoding == 'utf8-bom': return b'\xef\xbb\xbf' + text.encode('utf-8')
    if encoding == 'utf16le': return b'\xff\xfe' + text.encode('utf-16-le')
    if encoding == 'utf16be': return b'\xfe\xff' + text.encode('utf-16-be')
    raise ValueError(f'Unknown fixture encoding: {encoding}')


def reference_events(text, encoding, namespaces, resources):
    events, pending_namespaces = [], []
    state = dict(depth=0, dtd=False)
    catalog = {resource['system']: resource for resource in resources}

    def start(name, attributes):
        events.append(['start', name, tuple(sorted(zip(attributes[::2], attributes[1::2]))),
                       tuple(sorted(pending_namespaces))])
        pending_namespaces.clear()
        state['depth'] += 1

    def end(name):
        events.append(['end', name])
        state['depth'] -= 1

    def text_data(value):
        if not value or state['depth'] == 0 or state['dtd']: return
        if events and events[-1][0] == 'text': events[-1][1] += value
        else: events.append(['text', value])

    def comment(value):
        if not state['dtd']: events.append(['comment', value])

    def pi(target, data):
        if not state['dtd']: events.append(['pi', target, data])

    def configure(parser):
        parser.ordered_attributes = True
        parser.specified_attributes = False  # Include DTD-supplied defaults.
        parser.namespace_prefixes = namespaces
        parser.SetParamEntityParsing(expat.XML_PARAM_ENTITY_PARSING_ALWAYS)
        parser.StartElementHandler, parser.EndElementHandler = start, end
        parser.CharacterDataHandler = text_data
        parser.CommentHandler, parser.ProcessingInstructionHandler = comment, pi
        parser.StartNamespaceDeclHandler = lambda prefix, uri: pending_namespaces.append((prefix or '', uri or ''))
        parser.StartDoctypeDeclHandler = lambda *_: state.update(dtd=True)
        parser.EndDoctypeDeclHandler = lambda: state.update(dtd=False)

        def external(context, base, system, public):
            # Catalog-only resolution: this test never opens external files or
            # performs network requests, including for fuzz-like fixture URIs.
            if system not in catalog: raise ValueError(f'Unknown external fixture: {system}')
            resource = catalog[system]
            if base != resource['base']:
                raise ValueError(f'Wrong base for {system}: {base!r}, expected {resource["base"]!r}')
            child = parser.ExternalEntityParserCreate(context)
            configure(child)
            child.SetBase(resource['identity'])
            child.Parse(encoded(resource['xml'], resource['encoding']), True)
            return 1

        parser.ExternalEntityRefHandler = external

    parser = expat.ParserCreate(namespace_separator='|' if namespaces else None)
    configure(parser)
    parser.SetBase('memory:/roundtrip/document.xml')
    parser.Parse(encoded(text, encoding), True)
    if state['depth'] != 0 or state['dtd']: raise ValueError('Unbalanced reference-parser state')
    return events


def reference_controls():
    original = "<!--comment--><?pi data?><r xmlns:p='urn:p' a='one'><p:x/>text</r>"
    expected = reference_events(original, 'utf8', True, [])
    if not expected: raise ValueError('Reference parser produced no events')
    for old, new in [('comment', 'changed'), ('pi data', 'pi changed'), ("a='one'", "a='two'"),
                     ('>text<', '>changed<'), ('urn:p', 'urn:other'), ('p:x', 'p:y')]:
        if reference_events(original.replace(old, new), 'utf8', True, []) == expected:
            raise ValueError(f'Reference parser missed a semantic change: {old}')
    equivalent = [
        ("<r b='2' a='1'>a<![CDATA[b]]>&amp;</r>", "<r a='1' b='2'>ab&amp;</r>"),
        ("<!DOCTYPE r [<!ATTLIST r a CDATA 'default'>]><r/>", "<r a='default'/>"),
    ]
    for before, after in equivalent:
        if reference_events(before, 'utf8', True, []) != reference_events(after, 'utf8', True, []):
            raise ValueError('Reference parser misclassified an equivalent XML spelling')
    return 8


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--binary', type=Path, required=True)
    ap.add_argument('--output', type=Path)
    args = ap.parse_args()
    controls = reference_controls()
    proc = subprocess.run([str(args.binary.resolve()), '--emit-cases'], capture_output=True, text=True,
                          encoding='utf-8', timeout=120)
    if proc.returncode: raise RuntimeError(proc.stderr or 'Round-trip fixture generation failed')
    payload = json.loads(proc.stdout)
    if payload.get('schema') != 1 or not payload.get('cases'): raise ValueError('Empty/unknown fixture schema')
    failures = []
    for case in payload['cases']:
        try:
            before = reference_events(case['input'], case['encoding'], case['namespaces'], case['resources'])
            after = reference_events(case['output'], 'utf8', case['namespaces'], case['resources'])
            if before != after:
                mismatch = next((i for i, pair in enumerate(zip(before, after)) if pair[0] != pair[1]),
                                min(len(before), len(after)))
                raise ValueError(f'Event {mismatch}: {before[mismatch:mismatch+1]!r} != {after[mismatch:mismatch+1]!r}')
        except (expat.ExpatError, ValueError) as error:
            failures.append(dict(case, diagnostic=str(error)))
            print(f'{case["name"]}: {error}')
    report = dict(expat_version=expat.EXPAT_VERSION, oracle_controls_passed=controls, cases=len(payload['cases']),
                  passed=len(payload['cases']) - len(failures), failures=failures)
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    print(json.dumps({key: value for key, value in report.items() if key != 'failures'}))
    return bool(failures)


if __name__ == '__main__': raise SystemExit(main())
