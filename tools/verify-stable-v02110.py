#!/usr/bin/env python3
"""Verify exact v0.21.10 Stable candidate before read-only GUI acceptance.

This checks artifact identity, not a publisher signature. The optional
public key must match the independently provisioned build snapshot.
The publisher must still independently enforce its own trust policy.
"""
import hashlib
import json
import os
import re
import sys
import tempfile
from pathlib import Path

TAG = "v0.21.10"
ZIP = f"ISO-WCX-{TAG}.zip"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verify(folder, commit, expected_digest, key):
    require(re.fullmatch(r"[0-9a-f]{40}", commit), "invalid commit")
    require(re.fullmatch(r"[0-9a-f]{64}", expected_digest), "invalid expected digest")
    require(not key or re.fullmatch(r"[0-9a-f]{128}", key), "invalid key snapshot")
    paths = {p.name: p for p in folder.iterdir()}
    require(set(paths) == {ZIP, "SHA256SUMS.txt", "RELEASE_CANDIDATE.json"},
            "unexpected assets")
    require(all(p.is_file() and not p.is_symlink() for p in paths.values()),
            "nonregular asset")
    metadata = paths["RELEASE_CANDIDATE.json"]
    require(metadata.stat().st_size <= 4096, "oversized metadata")
    require(json.loads(metadata.read_text(encoding="utf-8")) ==
            {"tag": TAG, "commit": commit, "public_key_hex": key},
            "candidate metadata or key mismatch")
    expected_manifest = f"{expected_digest}  {ZIP}\n".encode("ascii")
    with paths["SHA256SUMS.txt"].open("rb") as stream:
        require(stream.read(len(expected_manifest)+1) == expected_manifest,
                "manifest mismatch")
    with paths[ZIP].open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    require(digest == expected_digest, "ZIP checksum mismatch")
    return digest


def selftest():
    commit = "a"*40
    payload = b"synthetic package identity"
    digest = hashlib.sha256(payload).hexdigest()
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        archive = root/ZIP
        manifest = root/"SHA256SUMS.txt"
        metadata = root/"RELEASE_CANDIDATE.json"
        for key in ("", "b"*128):
            archive.write_bytes(payload)
            exact_manifest = f"{digest}  {ZIP}\n".encode("ascii")
            manifest.write_bytes(exact_manifest)
            exact_metadata = json.dumps({"tag": TAG, "commit": commit,
                                         "public_key_hex": key})
            metadata.write_text(exact_metadata, encoding="utf-8")
            assert verify(root, commit, digest, key) == digest

            def refused(c=commit, d=digest, k=key):
                try:
                    verify(root, c, d, k)
                except ValueError:
                    return
                raise AssertionError("accepted mismatched candidate")

            refused(c="c"*40)
            refused(d="c"*64)
            refused(k="d"*128)
            manifest.write_bytes(exact_manifest+b"\n")
            refused()
            manifest.write_bytes(exact_manifest)
            archive.write_bytes(payload+b"tampered")
            refused()
            archive.write_bytes(payload)
            metadata.write_text(exact_metadata.replace(TAG, "v0.21.3"), encoding="utf-8")
            refused()
            metadata.write_text(exact_metadata, encoding="utf-8")
            extra = root/"unexpected"
            extra.write_bytes(b"x")
            refused()
            extra.unlink()
    print("PASS: exact Stable package identity, both key modes and tamper rejection")


if __name__ == "__main__":
    try:
        if sys.argv[1:] == ["--selftest"]:
            selftest()
        elif len(sys.argv) == 4:
            print(verify(Path(sys.argv[1]), sys.argv[2], sys.argv[3],
                         os.environ.get("RELEASE_PUBLIC_KEY", "")))
        else:
            raise ValueError("usage: verify-stable-v02110.py DIRECTORY COMMIT DIGEST")
    except (OSError, ValueError, TypeError) as exc:
        raise SystemExit(f"Stable candidate refused: {exc}")
