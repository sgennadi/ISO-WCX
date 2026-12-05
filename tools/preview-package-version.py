#!/usr/bin/env python3
"""Derive next-patch Preview identity from the CMake project declaration."""
import re
import sys
from pathlib import Path

PROJECT = re.compile(r"^project\(ISO_WCX VERSION ([0-9]+)\.([0-9]+)\.([0-9]+) LANGUAGES C CXX\)$", re.MULTILINE)


def preview_version(text):
    matches = PROJECT.findall(text)
    if len(matches) != 1:
        raise ValueError("expected exactly one ISO_WCX project version")
    major, minor, patch = map(int, matches[0])
    if not (0 <= major <= 65535 and 0 <= minor <= 65535 and 0 <= patch < 65535):
        raise ValueError("Preview version exceeds Windows VERSIONINFO field limit")
    return f"{major}.{minor}.{patch + 1}"


def selftest():
    def project(version):
        return f"project(ISO_WCX VERSION {version} LANGUAGES C CXX)\n"
    for version, expected in (("0.21.1", "0.21.2"), ("0.21.2", "0.21.3"),
                              ("1.9.99", "1.9.100"), ("65535.65535.65534", "65535.65535.65535")):
        assert preview_version(project(version)) == expected
    for bad in ("", project("0.21.1") * 2, project("0.21.65535"),
                project("65536.1.1"), project("1.65536.1"), project("1.2.-1"),
                project("1.2.3-rc"), "project(other VERSION 1.2.3 LANGUAGES C CXX)"):
        try:
            preview_version(bad)
        except ValueError:
            pass
        else:
            raise AssertionError(f"accepted invalid project declaration: {bad!r}")
    print("PASS: Preview version derivation (4 positive and 8 negative cases)")


if __name__ == "__main__":
    if sys.argv[1:] == ["--selftest"]:
        selftest()
    elif len(sys.argv) == 1:
        root = Path(__file__).resolve().parents[1]
        print("version=" + preview_version((root / "CMakeLists.txt").read_text(encoding="utf-8")))
    else:
        sys.exit("usage: preview-package-version.py [--selftest]")
