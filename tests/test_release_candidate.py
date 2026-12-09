#!/usr/bin/env python3
"""Exercise provenance rejection without publishing tags or releases."""
import copy
import importlib.util
from pathlib import Path
import unittest

MODULE = Path(__file__).resolve().parent / "validate-release-candidate.py"
if not MODULE.exists():
    MODULE = Path(__file__).resolve().parents[1] / "tools" / MODULE.name
spec = importlib.util.spec_from_file_location("candidate", MODULE)
candidate = importlib.util.module_from_spec(spec)
spec.loader.exec_module(candidate)

REPO = "sgennadi/ISO-WCX"
SHA = "1" * 40
OLD = "2" * 40
KEY = "ab" * 64
TAG = "v0.21.2"
NAME = f"ISO-WCX-Installable-{TAG}-Stable"
RUN = {"id": 42, "workflow_id": 8, "repository": {"full_name": REPO},
       "head_repository": {"full_name": REPO}, "head_branch": "main",
       "head_sha": SHA, "status": "completed", "conclusion": "success", "event": "push"}
ART = {"name": NAME, "id": 11, "expired": False}
META = {"tag": TAG, "commit": SHA, "public_key_hex": KEY}


class CandidateTests(unittest.TestCase):
    def run_check(self, run=RUN, main_sha=SHA):
        candidate.validate_run(run, REPO, SHA, main_sha, 8, 42)

    def test_valid_push(self):
        self.run_check()

    def test_valid_dispatch(self):
        self.run_check(dict(RUN, event="workflow_dispatch"))

    def test_stale_main(self):
        with self.assertRaises(ValueError):
            self.run_check(main_sha=OLD)

    def test_invalid_runs(self):
        cases = {"id": 43, "workflow_id": 9, "repository": {"full_name": "other/repo"},
                 "head_repository": {"full_name": "fork/repo"}, "head_branch": "feature",
                 "head_sha": OLD, "status": "in_progress", "conclusion": "failure",
                 "event": "pull_request"}
        for field, value in cases.items():
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.run_check(dict(RUN, **{field: value}))
        for field in RUN:
            missing = copy.deepcopy(RUN)
            del missing[field]
            with self.subTest(missing=field), self.assertRaises(ValueError):
                self.run_check(missing)

    def test_valid_artifact_across_pages(self):
        self.assertEqual(candidate.validate_artifacts([{"artifacts": []}, {"artifacts": [ART]}], NAME), 11)

    def test_invalid_artifacts(self):
        for artifacts in ([], [dict(ART, expired=True)], [dict(ART, expired=None)],
                          [dict(ART, id=0)], [dict(ART, id=True)], [dict(ART, id="11")],
                          [dict(ART, name="other")], [ART, dict(ART, id=12)],
                          [ART, dict(ART, id=12, expired=True)]):
            with self.subTest(artifacts=artifacts), self.assertRaises(ValueError):
                candidate.validate_artifacts([{"artifacts": artifacts}], NAME)
        with self.assertRaises(ValueError):
            candidate.validate_artifacts([{"artifacts": [ART]}, {"artifacts": [ART]}], NAME)

    def test_valid_metadata(self):
        candidate.validate_metadata(META, TAG, SHA, KEY)

    def test_invalid_metadata(self):
        for metadata in (dict(META, tag="v0.21.1"), dict(META, commit=OLD),
                         dict(META, public_key_hex=""), dict(META, public_key_hex="cd" * 64),
                         dict(META, extra=True), {}):
            with self.subTest(metadata=metadata), self.assertRaises(ValueError):
                candidate.validate_metadata(metadata, TAG, SHA, KEY)
        with self.assertRaises(ValueError):
            candidate.validate_metadata(dict(META, public_key_hex=""), TAG, SHA, "")


if __name__ == "__main__":
    unittest.main(verbosity=2)
