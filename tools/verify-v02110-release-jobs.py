#!/usr/bin/env python3
"""Reject Stable v0.21.10 publication without exact mandatory job acceptance."""
import json
import re
import sys
from pathlib import Path

REQUIRED = (
    "Stable independent partition-offset ISO and real BIOS/UEFI optical boot",
    "Verify Stable installable ZIP",
    "Actual TC INF installation - x86",
    "Actual TC INF installation - x64",
    "Stable offline Update and recovery acceptance",
    "Stable candidate handoff (no publication)",
)


def validate(pages, run_id, sha):
    if not isinstance(pages, list) or not pages:
        raise ValueError("missing job pages")
    if not re.fullmatch(r"[0-9a-f]{40}", sha) or type(run_id) is not int or run_id <= 0:
        raise ValueError("invalid source or run")
    jobs = []
    for page in pages:
        if not isinstance(page, dict) or not isinstance(page.get("jobs"), list):
            raise ValueError("invalid job page")
        if any(not isinstance(job, dict) for job in page["jobs"]):
            raise ValueError("invalid job entry")
        jobs.extend(page["jobs"])
    for name in REQUIRED:
        matches = [job for job in jobs if job.get("name") == name]
        if len(matches) != 1:
            raise ValueError("missing or ambiguous job: " + name)
        job = matches[0]
        if (job.get("run_id") != run_id or job.get("head_sha") != sha or
                job.get("status") != "completed" or job.get("conclusion") != "success"):
            raise ValueError("unaccepted or mismatched job: " + name)


def selftest():
    sha = "a" * 40
    jobs = [{"name": n, "run_id": 42, "head_sha": sha,
             "status": "completed", "conclusion": "success"} for n in REQUIRED]
    validate([{"jobs": jobs[:2]}, {"jobs": jobs[2:]}], 42, sha)

    def refused(bad):
        try:
            validate([{"jobs": bad}], 42, sha)
        except ValueError:
            return
        raise AssertionError("unaccepted jobs passed publication gate")

    refused([None])
    refused([42])
    for i in range(len(jobs)):
        refused(jobs[:i] + jobs[i+1:])
        refused(jobs + [jobs[i]])
        for patch in ({"conclusion": "skipped"}, {"conclusion": "failure"},
                      {"status": "in_progress"}, {"run_id": 43}, {"head_sha": "b"*40}):
            refused(jobs[:i] + [dict(jobs[i], **patch)] + jobs[i+1:])
        for field in ("name", "run_id", "head_sha", "status", "conclusion"):
            missing = dict(jobs[i])
            del missing[field]
            refused(jobs[:i] + [missing] + jobs[i+1:])
    print("PASS: mandatory Stable optical/ZIP/TC/handoff job provenance and refusal")


if __name__ == "__main__":
    try:
        if sys.argv[1:] == ["--selftest"]:
            selftest()
        elif len(sys.argv) == 4:
            validate(json.loads(Path(sys.argv[1]).read_text(encoding="utf-8")),
                     int(sys.argv[2]), sys.argv[3])
            print("PASS: all mandatory Stable v0.21.10 jobs accepted")
        else:
            raise ValueError("usage: verify-v02110-release-jobs.py JOBS_JSON RUN_ID SHA")
    except (OSError, ValueError, TypeError, AttributeError) as exc:
        raise SystemExit(f"Release refused: {exc}")
