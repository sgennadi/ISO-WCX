#!/usr/bin/env python3
"""Independently generate NTFS/VHDX byte fixtures for native stage validation."""
from pathlib import Path
import hashlib
import struct
import subprocess
import sys
import tempfile
from test_ntfs import (make_volume, SECTOR, SECTORS, CLUSTER,
                       ADS_RESIDENT_NAME, ADS_RESIDENT,
                       ADS_LARGE_LCN, ADS_LARGE)
from test_native_vhdx import make_image
from test_virtual_fat import build_disk, FAT_CONFIG, PARTITION_LBA, fat_set

def fat_case(root, kind):
    root.mkdir()
    raw = root / "disk.raw"
    contents = build_disk(raw, kind)
    disk = bytearray(raw.read_bytes())
    raw.unlink()
    total, reserved, fat_sectors, root_entries, _ = FAT_CONFIG[kind]
    part = PARTITION_LBA * SECTOR
    fat_at = part + reserved * SECTOR
    fat_len = fat_sectors * SECTOR
    first_data = part + (reserved + fat_sectors + (root_entries * 32 + 511) // 512) * SECTOR
    def cluster(n):
        return first_data + (n - 2) * SECTOR
    # Independently extend the untouched nested file across two digest blocks.
    long_data = bytes((i % 251 for i in range(64*1024 + 123)))
    count = (len(long_data) + SECTOR - 1) // SECTOR
    table = disk[fat_at:fat_at + fat_len]
    fat_set(table, kind, 5, 0)
    end = 0xffff if kind == "fat16" else 0x0fffffff
    for c in range(8, 8 + count):
        fat_set(table, kind, c, c + 1 if c + 1 < 8 + count else end)
    disk[fat_at:fat_at + fat_len] = table
    entry = cluster(2) + 64  # "." and ".." precede NESTED.TXT
    assert disk[entry:entry+11] == b"NESTED  TXT"
    struct.pack_into("<H", disk, entry+26, 8)
    struct.pack_into("<I", disk, entry+28, len(long_data))
    disk[cluster(8):cluster(8)+len(long_data)] = long_data
    (root / "before.vhdx").write_bytes(make_image(disk))
    payload = b"Q" * len(contents["README.TXT"])
    (root / "payload.bin").write_bytes(payload)
    disk[cluster(3):cluster(3)+SECTOR] = payload[:SECTOR]
    disk[cluster(7):cluster(7)+len(payload)-SECTOR] = payload[SECTOR:]
    (root / "after.vhdx").write_bytes(make_image(disk))
    for name, offset in (("untouched-lfn", cluster(4)),
                         ("untouched-first-block", cluster(8)+17),
                         ("untouched-last-block", cluster(8)+len(long_data)-1)):
        disk[offset] ^= 1
        (root / (name+".vhdx")).write_bytes(make_image(disk))
        disk[offset] ^= 1
    short = disk.index(b"LONGNA~1TXT")
    for name, offset in (("metadata-attributes", short+11),
                         ("metadata-time", short+22)):
        disk[offset] ^= 1
        (root / (name+".vhdx")).write_bytes(make_image(disk))
        disk[offset] ^= 1

def main(exe):
    with tempfile.TemporaryDirectory(prefix="wcx-native-stage-") as work:
        root = Path(work)
        fs = root / "volume.img"
        make_volume(fs, mutation="blank_boot")
        volume = fs.read_bytes()
        lba = 2048
        second_lba = lba + SECTORS + 8
        disk = bytearray((second_lba + 64 + 8) * SECTOR)
        disk[446 + 4] = 7
        struct.pack_into("<II", disk, 446 + 8, lba, SECTORS)
        disk[462 + 4] = 7
        struct.pack_into("<II", disk, 462 + 8, second_lba, 64)
        disk[510:512] = b"\x55\xaa"
        at = lba * SECTOR
        disk[at:at + len(volume)] = volume
        disk[second_lba*SECTOR:second_lba*SECTOR+64*SECTOR] = b"P"*(64*SECTOR)
        (root / "before.vhdx").write_bytes(make_image(disk))
        payload = b"Z" * 6000
        (root / "payload.bin").write_bytes(payload)
        # Existing README.TXT occupies two non-consecutive clusters.
        disk[at + 20*CLUSTER:at + 21*CLUSTER] = payload[:CLUSTER]
        disk[at + 22*CLUSTER:at + 22*CLUSTER + 1904] = payload[CLUSTER:]
        (root / "after.vhdx").write_bytes(make_image(disk))
        disk[at + 20*CLUSTER] ^= 1
        (root / "wrong.vhdx").write_bytes(make_image(disk))
        disk[at + 20*CLUSTER] ^= 1
        # Each mutant has the correct edited stream, identical partition
        # geometry and exactly one changed byte outside the selected range.
        for name, offset in (("boot-change", 10), ("prefix-end", at-1),
                             ("suffix-start", at+len(volume)),
                             ("neighbor-change", second_lba*SECTOR+123),
                             ("last-byte", len(disk)-1)):
            disk[offset] ^= 1
            (root / (name + ".vhdx")).write_bytes(make_image(disk))
            disk[offset] ^= 1
        for name, offset in (("untouched-resident", disk.index(b"NESTED DATA")),
                             ("untouched-unicode", disk.index(b"HELLO NTFS")),
                             ("untouched-sparse", at+25*CLUSTER)):
            disk[offset] ^= 1
            (root / (name+".vhdx")).write_bytes(make_image(disk))
            disk[offset] ^= 1
        welcome = disk.index("Welcome 📦.txt".encode("utf-16le"))
        file_name = welcome - 66
        for name, offset in (("metadata-attributes", file_name+56),
                             ("metadata-created", file_name+8),
                             ("metadata-modified", file_name+16),
                             ("metadata-mft-change", file_name+24),
                             ("metadata-accessed", file_name+32)):
            disk[offset] ^= 1
            (root / (name+".vhdx")).write_bytes(make_image(disk))
            disk[offset] ^= 1
        for name, offset in (("ads-resident", disk.index(ADS_RESIDENT)),
                             ("ads-nonresident-first", at+ADS_LARGE_LCN*CLUSTER+17),
                             ("ads-nonresident-last", at+ADS_LARGE_LCN*CLUSTER+len(ADS_LARGE)-1),
                             ("ads-name", disk.index(ADS_RESIDENT_NAME.encode("utf-16le")))):
            disk[offset] ^= 1
            (root / (name+".vhdx")).write_bytes(make_image(disk))
            disk[offset] ^= 1
        for kind in ("fat16", "fat32"):
            fat_case(root/kind, kind)
        def hashes():
            return {p.relative_to(root): hashlib.sha256(p.read_bytes()).digest()
                    for p in root.rglob("*.vhdx")}
        before = hashes()
        subprocess.run([str(exe), "--verify", str(root)], check=True, timeout=120)
        assert hashes() == before, "native verification modified a fixture"

if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve())
