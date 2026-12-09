"""Portable regression tests for the real-host QA journal reader."""
import json
from pathlib import Path
import tempfile
import unittest

from tc_journal import read_completed_records, verified_open, validate_delete_confirmation


class JournalTests(unittest.TestCase):
    def test_inflight_tail_and_missing_log(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "operations.jsonl"
            self.assertEqual(read_completed_records(path), [])
            first = b'{"event":"start"}\n'
            second = b'{"event":"complete"}'
            path.write_bytes(first + second[:7])
            self.assertEqual(read_completed_records(path), [{"event": "start"}])
            path.write_bytes(first + second)
            self.assertEqual(len(read_completed_records(path)), 1)
            path.write_bytes(first + second + b"\n")
            self.assertEqual(len(read_completed_records(path)), 2)

    def test_malformed_committed_record_is_not_hidden(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "operations.jsonl"
            path.write_bytes(b'{"event":\n')
            with self.assertRaises(json.JSONDecodeError):
                read_completed_records(path)
            path.write_bytes(b'[]\n')
            with self.assertRaises(ValueError):
                read_completed_records(path)

    def test_delete_confirmation_transient_caption(self):
        expected = r"image2\EDIT.TXT"
        body = (r"Total Commander | &Yes | &No | Cancel | "
                r"Do you really want to remove the selected file image2\EDIT.TXT from archive?")
        validate_delete_confirmation("", body, expected)
        validate_delete_confirmation("total commander", body, expected)
        validate_delete_confirmation("Total Commander",
                                     body.replace("image2\\EDIT.TXT", "IMAGE2/EDIT.TXT"),
                                     expected)
        for bad in (body.replace("image2", "image1"),
                    body.replace("EDIT.TXT", "BIG.BIN"),
                    body.replace("selected file", "selected files"),
                    body + " | " + body):
            with self.assertRaises(RuntimeError):
                validate_delete_confirmation("", bad, expected)
        with self.assertRaises(RuntimeError):
            validate_delete_confirmation("", body.replace("Total Commander", "Other"), expected)

    def test_open_identity_and_failure(self):
        valid = dict(event="complete", action="open", code=0,
                     build="0.21.3 RC1 B32", format="wim")
        args = ("wim", "0.21.3 RC1 B32")
        self.assertIsNone(verified_open([dict(valid, event="start")], *args))
        self.assertEqual(verified_open([valid], *args), valid)
        for field, value in (("build", "0.21.1"), ("format", "iso"), ("code", 14)):
            invalid = dict(valid, **{field: value})
            with self.assertRaises(RuntimeError):
                verified_open([invalid, valid], *args)


if __name__ == "__main__":
    unittest.main()
