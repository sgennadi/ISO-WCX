#!/usr/bin/env python3
"""Independently generate NTFS/VHDX byte fixtures for native stage validation."""
from pathlib import Path
import hashlib
import struct
import subprocess
import sys
import tempfile
from test_ntfs import make_volume, SECTOR, SECTORS, CLUSTER
from test_native_vhdx import make_image

def main(exe):
    with tempfile.TemporaryDirectory(prefix="wcx-native-stage-") as work:
        root = Path(work)
        fs = root / "volume.img"
        make_volume(fs, mutation="blank_boot")
        volume = fs.read_bytes()
        lba = 2048
        disk = bytearray((lba + SECTORS + 8) * SECTOR)
        disk[446 + 4] = 7
        struct.pack_into("<II", disk, 446 + 8, lba, SECTORS)
        disk[510:512] = b"\x55\xaa"
        at = lba * SECTOR
        disk[at:at + len(volume)] = volume
        (root / "before.vhdx").write_bytes(make_image(disk))
        payload = b"Z" * 6000
        (root / "payload.bin").write_bytes(payload)
        # Existing README.TXT occupies two non-consecutive clusters.
        disk[at + 20*CLUSTER:at + 21*CLUSTER] = payload[:CLUSTER]
        disk[at + 22*CLUSTER:at + 22*CLUSTER + 1904] = payload[CLUSTER:]
        (root / "after.vhdx").write_bytes(make_image(disk))
        disk[at + 20*CLUSTER] ^= 1
        (root / "wrong.vhdx").write_bytes(make_image(disk))
        def hashes():
            return {p.name: hashlib.sha256(p.read_bytes()).digest()
                    for p in root.glob("*.vhdx")}
        before = hashes()
        subprocess.run([str(exe), "--verify", str(root)], check=True, timeout=45)
        assert hashes() == before, "native verification modified a fixture"

if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
