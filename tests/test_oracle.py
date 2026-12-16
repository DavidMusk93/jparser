"""Negative controls for the independent JSON projection oracle."""

import os
import subprocess
import sys
import unittest
from pathlib import Path

from differential import kind, load, verify


def result(matches, *, missing_mask=0, monotone=1):
    return {
        "status": 0,
        "error_offset": 0,
        "matches": matches,
        "missing_mask": missing_mask,
        "monotone": monotone,
    }


class OracleTests(unittest.TestCase):
    def test_rejects_inexact_selected_spans(self):
        controls = [
            (b'{"a":1.0}', 2, b"1.0", b"1"),
            (b'{"a":1.00000000000000001}', 2, b"1.00000000000000001", b"1"),
            (b'{"a":1e9999}', 2, b"1e9999", b"1e999"),
            (b'{"a": 1 }', 2, b"1", b" 1 "),
            (b'{"a":"a"}', 1, b'"a"', b'"a"'),
            (b'{"a":1,"ignored":1}', 2, b"1", b"1"),
            (b'{"a":[1],"ignored":[true]}', 4, b"[1]", b"[true]"),
            (b'{"a":[true],"ignored":[1]}', 4, b"[true]", b"[1]"),
            (b'{"a":[{}],"ignored":[[]]}', 4, b"[{}]", b"[[]]"),
            (b'{"a":[[]],"ignored":[{}]}', 4, b"[[]]", b"[{}]"),
            (b'{"a":{},"ignored":[]}', 3, b"{}", b"[]"),
        ]
        for index, (raw, value_kind, token, wrong_token) in enumerate(controls):
            with self.subTest(raw=raw):
                start = raw.index(token, raw.index(b":") + 1)
                correct = [0, value_kind, start, len(token)]
                verify(raw, result([correct]), index, ["a"])
                wrong_start = raw.index(wrong_token)
                if raw == b'{"a":1,"ignored":1}':
                    wrong_start = raw.rindex(wrong_token)
                wrong = [0, value_kind, wrong_start, len(wrong_token)]
                self.assertNotEqual(correct, wrong)
                with self.assertRaises(AssertionError):
                    verify(raw, result([wrong]), index, ["a"])

    def test_rejects_incorrect_metadata(self):
        raw = b'{"a":1}'
        controls = [
            {"status": 1},
            {"matches": []},
            {"matches": [[0, 2, 5, 1], [0, 2, 5, 1]]},
            {"matches": [[1, 2, 5, 1]]},
            {"matches": [[0, 1, 5, 1]]},
            {"matches": [[0, 2, -1, 1]]},
            {"matches": [[0, 2, 5, 100]]},
            {"missing_mask": 1},
            {"monotone": 0},
        ]
        for changes in controls:
            with self.subTest(changes=changes), self.assertRaises(AssertionError):
                verify(raw, result([[0, 2, 5, 1]]) | changes, 0, ["a"])

    def test_numbers_are_tagged_lexemes(self):
        tokens = [
            b"0", b"-0", b"1", b"1.0", b"1.00000000000000001", b"1e9999",
            b"7" * 4301, b"9" * 5000, b"1e" + b"9" * 5000,
            b"-1.0e-" + b"9" * 5000,
        ]
        for token in tokens:
            with self.subTest(prefix=token[:24], length=len(token)):
                value = load(token)
                self.assertNotIsInstance(value, (int, float, str))
                self.assertEqual(value.lexeme, token.decode("ascii"))
                self.assertEqual(kind(value), 2)
        self.assertNotEqual(load(b"1"), load(b"1.0"))
        self.assertNotEqual(load(b"1"), load(b"true"))
        self.assertNotEqual(load(b"1e9999"), load(b"1e999"))

    def test_accepts_selected_and_unselected_large_numbers(self):
        for token in [b"1" * 4301, b"9" * 5000, b"1e9999", b"1e" + b"9" * 5000]:
            with self.subTest(prefix=token[:24], length=len(token)):
                selected = b'{"a":' + token + b"}"
                verify(selected, result([[0, 2, 5, len(token)]]), 0, ["a"])
                unselected = b'{"ignored":' + token + b',"a":null}'
                verify(unselected, result([[0, 7, len(token) + 16, 4]]), 0, ["a"])
                nested = b'{"ignored":[' + token + b'],"a":[' + token + b"]}"
                start = nested.index(b',"a":') + 5
                verify(nested, result([[0, 4, start, len(token) + 2]]), 0, ["a"])

    def test_duplicate_order_and_utf8_byte_offsets(self):
        raw = (
            b' \n{"ignored":"\xc3\xa9", "\\u0062": [1,true],'
            b' "a":"\xf0\x9f\x98\x80", "\\u0061": null, "": {}} \r\n'
        )
        matches = [
            [1, 4, raw.index(b"[1,true]"), 8],
            [0, 1, raw.index(b'"\xf0\x9f\x98\x80"'), 6],
            [0, 7, raw.index(b"null"), 4],
            [2, 3, raw.index(b"{}"), 2],
        ]
        verify(raw, result(matches, missing_mask=8, monotone=0), 0, ["a", "b", "", "absent"])
        wrong = [matches[1], matches[0], *matches[2:]]
        with self.assertRaises(AssertionError):
            verify(raw, result(wrong, missing_mask=8, monotone=0), 0, ["a", "b", "", "absent"])

    def test_many_multibyte_members(self):
        chunks = [b"{"]
        offset = 1
        matches = []
        for index in range(2048):
            prefix = (b"," if index else b"") + b'"ignored":"\xe2\x82\xac","a":'
            token = b'"\xf0\x9f\x98\x80"'
            chunks.extend([prefix, token])
            matches.append([0, 1, offset + len(prefix), len(token)])
            offset += len(prefix) + len(token)
        chunks.append(b"}")
        verify(b"".join(chunks), result(matches), 0, ["a"])

    def test_valid_empty_and_unselected_objects(self):
        for raw in [b"{}", b" \n{ \t}\r", b'{"ignored":[{},[],true,false,null,"",1.0]}']:
            with self.subTest(raw=raw):
                verify(raw, result([], missing_mask=1), 0, ["a"])

    def test_invalid_documents_cannot_be_certified(self):
        documents = [
            b"", b"\xef\xbb\xbf{}", b"[]", b"null", b"1", b'"a"',
            b'{"a":1,}', b'{"a" 1}', b"{1:2}", b'{"a":1 "b":2}',
            b'{"a":1}x', b'{"a":1}\0', b'{"a":1} {}',
            b'{"a":1,"ignored":"\\ud800"}',
            b'{"a":1,"ignored":{"\\udfff":0}}',
            b'{"a":1,"ignored":[{"x":"\\ud800"}]}',
            b'{"a":1,"ignored":"ok","ignored":"\\udfff"}',
            b'{"a":1,"ignored":"\xff"}',
        ]
        for token in [b"01", b"1.", b"1e", b"1e+", b"+1", b"--1", b"NaN", b"Infinity"]:
            documents.extend([b'{"a":' + token + b"}", b'{"ignored":' + token + b"}"])
        for raw in documents:
            with self.subTest(raw=raw):
                rejected = result([]) | {"status": 1, "error_offset": len(raw)}
                verify(raw, rejected, 0, ["a"])
                with self.assertRaises(AssertionError):
                    verify(raw, result([]), 0, ["a"])
                with self.assertRaises(AssertionError):
                    verify(raw, rejected | {"matches": [[0, 2, 5, 1]]}, 0, ["a"])
                with self.assertRaises(AssertionError):
                    verify(raw, rejected | {"error_offset": len(raw) + 1}, 0, ["a"])

    def test_load_preserves_full_document_unicode_validation(self):
        for raw in [
            b'{"ignored":"\\ud800"}',
            b'{"ignored":{"\\udfff":0}}',
            b'{"ignored":[{"x":"\\ud800"}]}',
            b'{"ignored":"valid","ignored":"\\udfff"}',
            b'{"ignored":"\xff"}',
        ]:
            with self.subTest(raw=raw), self.assertRaises((ValueError, UnicodeError)):
                load(raw)
        self.assertEqual(load(b'"\\ud834\\udd1e"'), "\U0001d11e")

    def test_optimized_python_rejects_empty_runner(self):
        environment = os.environ | {"PYTHONOPTIMIZE": "1", "PYTHONDONTWRITEBYTECODE": "1"}
        run = subprocess.run(
            [sys.executable, "-B", str(Path(__file__).with_name("differential.py")),
             "/bin/true", "--count", "0"],
            capture_output=True, text=True, env=environment, check=False,
        )
        self.assertNotEqual(run.returncode, 0, (run.stdout, run.stderr))
        self.assertNotIn('"status": "passed"', run.stdout)

    def test_optimized_python_rejects_incorrect_metadata(self):
        program = (
            "from differential import verify\n"
            f"verify(b'{{\"a\":1}}', {result([[0, 2, 5, 1]], missing_mask=1)!r}, 0, ['a'])"
        )
        environment = os.environ | {"PYTHONOPTIMIZE": "1", "PYTHONDONTWRITEBYTECODE": "1"}
        run = subprocess.run(
            [sys.executable, "-B", "-c", program], cwd=Path(__file__).parent,
            capture_output=True, text=True, env=environment, check=False,
        )
        self.assertNotEqual(run.returncode, 0, (run.stdout, run.stderr))
        self.assertIn("AssertionError", run.stderr)


if __name__ == "__main__":
    unittest.main()
