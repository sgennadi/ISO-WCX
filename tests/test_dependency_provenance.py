#!/usr/bin/env python3
"""Offline source-identity regression, not a legal or licensing approval."""
import hashlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# Git blob IDs from the independently compared upstream files.
# Source synchronization requires a deliberate provenance/notice review.
BLOBS = {
    "third_party/tiny_aes/aes.c": "4481f7b24ec964019d38669842913fd571d28ba3",
    "third_party/tiny_aes/aes.h": "b29b6683549632676ec11c06eb86efd02964db57",
    "third_party/tiny_aes/UNLICENSE.txt": "68a49daad8ff7e35068f2b7a97d643aab440eaec",
    "src/vendor/universal_diagnostics_embedded.cpp": "e06f196070f902723ab12ede1fcab56d59b7899d",
    "src/vendor/universal_diagnostics_embedded.hpp": "ee8f61b0577f4c87cd26ac798288faebf2c5277e",
}

PINS = (
    "URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23",
    "URL_HASH SHA256=ab5a03176ee106d3f0fa90e381da478ddae405918153cca248e682cd0c4a2269",
    "GIT_TAG 47d794151b2b64f6aba60304e6480f4f5a2bc24b",
)

def require(condition, message):
    if not condition:
        raise SystemExit("Provenance regression: " + message)

def main():
    for path, expected in BLOBS.items():
        # Accept checkout CRLF conversion only when the tracked upstream blob
        # was LF; every other byte must match.
        data = (ROOT / path).read_bytes()
        def blob_id(payload):
            return hashlib.sha1(b"blob " + str(len(payload)).encode("ascii") +
                                b"\x00" + payload).hexdigest()
        require(expected in (blob_id(data), blob_id(data.replace(b"\r\n", b"\n"))),
                f"{path} differs from the reviewed source; review the update")
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    notices = (ROOT / "THIRD_PARTY_NOTICES.txt").read_text(encoding="utf-8")
    for pin in PINS:
        require(cmake.count(pin) == 1, "dependency pin changed: " + pin)
        require(pin.split("=")[-1].split()[-1] in notices, "pinned dependency missing in notices")
    unlicense = (ROOT / "third_party/tiny_aes/UNLICENSE.txt").read_text(encoding="utf-8").strip()
    require(unlicense in notices, "tiny-AES upstream license missing")
    require("23856752fbd139da0b8ca6e471a13d5bcc99a08d" in notices, "tiny-AES revision missing")
    print("PASS: five vendored source identities, three build pins and matching notices")
    print("NOTE: source identity does not resolve outstanding redistribution review")

if __name__ == "__main__":
    main()
