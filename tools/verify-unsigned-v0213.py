#!/usr/bin/env python3
"""Validate an explicitly unsigned v0.21.3 artifact, not publisher identity."""
import hashlib
import json
import re
import sys
from pathlib import Path

def verify(folder, commit):
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("invalid commit")
    paths = {p.name: p for p in folder.iterdir()}
    zipname = "ISO-WCX-v0.21.3.zip"
    if set(paths) != {zipname, "SHA256SUMS.txt", "RELEASE_CANDIDATE.json"}:
        raise ValueError("unexpected assets")
    if any(p.is_symlink() or not p.is_file() for p in paths.values()):
        raise ValueError("nonregular asset")
    metadata = json.loads(paths["RELEASE_CANDIDATE.json"].read_text(encoding="utf-8"))
    if metadata != {"tag": "v0.21.3", "commit": commit, "public_key_hex": ""}:
        raise ValueError("candidate is not the exact unprovisioned version")
    manifest = paths["SHA256SUMS.txt"].read_bytes()
    match = re.fullmatch(rb"([0-9a-f]{64})  ISO-WCX-v0\.21\.3\.zip\n", manifest)
    if not match:
        raise ValueError("invalid checksum manifest")
    with paths[zipname].open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if digest != match[1].decode("ascii"):
        raise ValueError("ZIP checksum mismatch")
    return digest

if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: verify-unsigned-v0213.py DIRECTORY COMMIT")
    try:
        print(verify(Path(sys.argv[1]), sys.argv[2]))
    except (OSError, ValueError, TypeError) as exc:
        raise SystemExit(f"Unsigned candidate refused: {exc}")
