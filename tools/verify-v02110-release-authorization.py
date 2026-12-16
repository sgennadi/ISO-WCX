#!/usr/bin/env python3
"""Version-specific unsigned release authorization; no publication side effects."""

import json
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APPROVAL = b"v0.21.10 UNSIGNED\n"
REPOSITORY = "sgennadi/ISO-WCX"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def validate(event_name, confirmation, key, approval, event, sha, repository):
    require(repository == REPOSITORY, "wrong release repository")
    require(re.fullmatch(r"[0-9a-f]{40}", sha), "invalid publication SHA")
    require(not key, "configured release key requires signed publication")
    if event_name == "workflow_dispatch":
        require(confirmation == "v0.21.10 UNSIGNED", "missing exact manual approval")
        return
    require(event_name == "workflow_run", "unsupported publication event")
    require(approval == APPROVAL, "missing exact version-specific automatic approval")
    require((event.get("repository") or {}).get("full_name") == repository,
            "wrong triggering repository")
    require(event.get("action") == "completed", "workflow not completed")
    run = event.get("workflow_run") or {}
    require((run.get("head_repository") or {}).get("full_name") == repository,
            "fork workflow refused")
    require(run.get("head_branch") == "main" and run.get("head_sha") == sha,
            "triggering main source differs")
    require(run.get("status") == "completed" and run.get("conclusion") == "success",
            "triggering workflow not successful")
    require(run.get("event") in ("push", "workflow_dispatch"),
            "triggering event not eligible")
    require(type(run.get("id")) is int and run["id"] > 0,
            "invalid triggering run ID")


def selftest():
    sha = "a" * 40
    run = {"head_repository": {"full_name": REPOSITORY}, "head_branch": "main",
           "head_sha": sha, "status": "completed", "conclusion": "success",
           "event": "push", "id": 42}
    event = {"action": "completed", "repository": {"full_name": REPOSITORY},
             "workflow_run": run}
    valid = ("workflow_run", "", "", APPROVAL, event, sha, REPOSITORY)
    validate(*valid)
    validate("workflow_dispatch", "v0.21.10 UNSIGNED", "", b"", {}, sha, REPOSITORY)

    def refused(*args):
        try:
            validate(*args)
        except (ValueError, TypeError, AttributeError):
            return
        raise AssertionError("unapproved release accepted")

    for i, value in ((0, "pull_request"), (2, "b"*128),
                     (3, b""), (3, b"v0.21.9 UNSIGNED\n"),
                     (3, APPROVAL+b"\n"), (5, "b"*40), (6, "fork/repo")):
        args = list(valid)
        args[i] = value
        refused(*args)
    for change in ({"head_repository": {"full_name": "fork/repo"}},
                   {"head_branch": "release"}, {"head_sha": "b"*40},
                   {"status": "in_progress"}, {"conclusion": "failure"},
                   {"event": "pull_request"}, {"id": 0}, {"id": True}):
        refused(*valid[:4], dict(event, workflow_run=dict(run, **change)), *valid[5:])
    refused(*valid[:4], dict(event, action="requested"), *valid[5:])
    refused(*valid[:4], dict(event, repository={"full_name": "fork/repo"}), *valid[5:])
    for confirmation in ("", "v0.21.9 UNSIGNED", "v0.21.10", "v0.21.10 UNSIGNED "):
        refused("workflow_dispatch", confirmation, "", APPROVAL, event, sha, REPOSITORY)
    refused("workflow_dispatch", "v0.21.10 UNSIGNED", "b"*128, b"", {}, sha, REPOSITORY)
    print("PASS: exact-version automatic/manual authorization and refusal")


if __name__ == "__main__":
    try:
        if sys.argv[1:] == ["--selftest"]:
            selftest()
        elif len(sys.argv) == 1:
            name = os.environ["RELEASE_EVENT"]
            approval = ((ROOT / ".github/release-authorizations/v0.21.10.txt").read_bytes()
                        if name == "workflow_run" else b"")
            event = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text(encoding="utf-8"))
            validate(name, os.environ.get("CONFIRM_UNSIGNED", ""),
                     os.environ.get("RELEASE_PUBLIC_KEY", ""), approval, event,
                     os.environ["GITHUB_SHA"], os.environ["GITHUB_REPOSITORY"])
            print("PASS: v0.21.10-only unsigned publication authorization")
        else:
            raise ValueError("invalid authorization command")
    except (OSError, ValueError, TypeError, AttributeError, KeyError) as exc:
        raise SystemExit(f"Unsigned release refused: {exc}")
