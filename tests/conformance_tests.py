"""Conformance-runner regressions for Windows paths and subprocess encodings."""
import json
from pathlib import Path, PurePosixPath, PureWindowsPath
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from conformance import checker_result, expected_ok, manifest_test_path


class ConformanceTests(unittest.TestCase):
    def child(self, output, *, error=b'', exit_code=0):
        script = (f'import sys; sys.stdout.buffer.write({output!r}); '
                  f'sys.stderr.buffer.write({error!r}); sys.exit({exit_code})')
        # Model Python 3.12's default Windows text-pipe decoding on any host.
        with patch('subprocess._text_encoding', return_value='cp1252'):
            return checker_result([sys.executable, '-c', script])

    def test_utf8_canonical_output(self):
        expected = dict(ok=True, canonical='<r>\u0410\u6f22\U0001f600\r\n</r>')
        self.assertEqual(self.child(json.dumps(expected, ensure_ascii=False).encode('utf-8')), expected)

    def test_utf8_rejection_diagnostic(self):
        expected = dict(ok=False, code='syntax', message='Invalid name: \u0410\u6f22', source='\u6f22.xml')
        self.assertEqual(self.child(json.dumps(expected, ensure_ascii=False).encode('utf-8'), exit_code=1), expected)

    def test_invalid_checker_output(self):
        for output, error in [(b'not JSON', b'failed: \xff'), (b'{"ok":true,"canonical":"\xff"}', b'')]:
            with self.subTest(output=output):
                actual = self.child(output, error=error, exit_code=2)
                self.assertFalse(actual['ok'])
                self.assertEqual(actual['code'], 'harness_failure')
                self.assertEqual(actual['exit_code'], 2)
                self.assertTrue(actual['message'])
                self.assertIn('\\xff', actual['message'])

    def test_version_1_7_must_be_rejected(self):
        case = dict(ID='x-rmt-008b', TYPE='valid')
        self.assertFalse(expected_ok(case, 'well_formed'))
        self.assertFalse(expected_ok(case, 'dtd'))
        self.assertTrue(expected_ok(dict(ID='other', TYPE='valid'), 'well_formed'))
        self.assertFalse(expected_ok(dict(ID='other', TYPE='not-wf'), 'dtd'))

    def test_manifest_path_correction(self):
        for path_type, location in [(PurePosixPath, '/suite/xmlconf'), (PureWindowsPath, r'D:\suite\xmlconf')]:
            root = path_type(location)
            for group, corrected in [('eduni/namespaces/misc', True), ('eduni/misc', False),
                                      ('eduni/namespaces/miscellaneous', False)]:
                with self.subTest(path_type=path_type.__name__, group=group):
                    path, correction = manifest_test_path(root, root / group, '001.xml')
                    self.assertEqual(path, root / ('eduni/misc' if corrected else group) / '001.xml')
                    self.assertEqual(correction is not None, corrected)


if __name__ == '__main__': unittest.main()
