#!/usr/bin/env python3
"""Fail-closed validation of GitHub Stable candidate provenance."""
import argparse
import json
import re
from pathlib import Path


def require(condition, message):
    if not condition:
        raise ValueError(message)


def validate_run(run, repo, commit, main_sha, workflow_id, run_id):
    require(re.fullmatch(r"[0-9a-f]{40}", commit), "invalid source SHA")
    require(main_sha == commit, "main no longer matches publication commit")
    require(run.get("id") == run_id, "wrong build run ID")
    require(run.get("workflow_id") == workflow_id, "wrong build workflow")
    require((run.get("repository") or {}).get("full_name") == repo,
            "wrong build repository")
    require((run.get("head_repository") or {}).get("full_name") == repo,
            "fork candidate refused")
    require(run.get("head_branch") == "main" and run.get("head_sha") == commit,
            "candidate source mismatch")
    require(run.get("status") == "completed" and run.get("conclusion") == "success",
            "candidate build not successful")
    require(run.get("event") in ("push", "workflow_dispatch"),
            "candidate event not eligible for publication")


def validate_artifacts(pages, name):
    require(isinstance(pages, list) and bool(pages), "invalid artifact pages")
    matches = []
    for page in pages:
        require(isinstance(page, dict) and isinstance(page.get("artifacts"), list),
                "invalid artifact listing")
        matches.extend(item for item in page["artifacts"] if item.get("name") == name)
    require(len(matches) == 1, "missing or ambiguous candidate artifact")
    require(matches[0].get("expired") is False, "candidate artifact expired")
    require(type(matches[0].get("id")) is int and matches[0]["id"] > 0,
            "invalid candidate artifact ID")
    return matches[0]["id"]


def validate_metadata(metadata, tag, commit, public_key):
    require(re.fullmatch(r"v[0-9]{1,7}\.[0-9]{1,7}\.[0-9]{1,7}", tag),
            "invalid candidate version")
    require(re.fullmatch(r"[0-9a-f]{40}", commit), "invalid source SHA")
    require(re.fullmatch(r"[0-9a-f]{128}", public_key), "missing or invalid release key")
    require(metadata == {"tag": tag, "commit": commit, "public_key_hex": public_key},
            "candidate metadata or pinned release key mismatch")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="mode", required=True)
    run = commands.add_parser("run")
    run.add_argument("--run-json", type=Path, required=True)
    run.add_argument("--repo", required=True)
    run.add_argument("--commit", required=True)
    run.add_argument("--main-sha", required=True)
    run.add_argument("--workflow-id", type=int, required=True)
    run.add_argument("--run-id", type=int, required=True)
    artifacts = commands.add_parser("artifacts")
    artifacts.add_argument("--pages", type=Path, required=True)
    artifacts.add_argument("--name", required=True)
    metadata = commands.add_parser("metadata")
    metadata.add_argument("--file", type=Path, required=True)
    metadata.add_argument("--tag", required=True)
    metadata.add_argument("--commit", required=True)
    metadata.add_argument("--public-key", required=True)
    args = parser.parse_args()
    try:
        if args.mode == "run":
            validate_run(json.loads(args.run_json.read_text(encoding="utf-8")),
                         args.repo, args.commit, args.main_sha, args.workflow_id, args.run_id)
        elif args.mode == "artifacts":
            print(validate_artifacts(json.loads(args.pages.read_text(encoding="utf-8")), args.name))
        else:
            validate_metadata(json.loads(args.file.read_text(encoding="utf-8")),
                              args.tag, args.commit, args.public_key)
    except (OSError, ValueError, TypeError, AttributeError) as exc:
        parser.exit(1, f"Release candidate refused: {exc}\n")


if __name__ == "__main__":
    main()
