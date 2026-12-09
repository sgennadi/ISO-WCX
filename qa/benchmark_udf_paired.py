"""Paired bridge and native UDF timings using actual PackFilesW exports.

Pinned source commits, one Windows runner, balanced pairs, independent
payload/metadata readback outside timing; no claim about a TC GUI or SMB.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import sys

from benchmark_fast_engines import B, MIB, both, comparison, digest, iso_extract_hash, iso_record, run, timed
from benchmark_iso_large_payload import payload
from test_udf_bridge_edit import descriptor_bridge
from test_udf_edit import fid, p16, p32, p64
from test_udf_allocator import bitmap_image, update_tag, PARTITION, BITMAP_LOGICAL, INTEGRITY_LBA
from test_udf_batch import validate_root_fids

COMMITS = {
    "B35": "93ee0d41272165f10eee1369322b655815d994e0",
    "B36": "8bfea9987c0769f952968977177de9c295d235f8",
    "B37": "bbefc7a8fd761feeef978f88b2d4d37ee826529f",
}
COUNT = 1000


def u16(data, at):
    return struct.unpack_from("<H", data, at)[0]


def u32(data, at):
    return struct.unpack_from("<I", data, at)[0]


def u64(data, at):
    return struct.unpack_from("<Q", data, at)[0]


def native_items(image):
    """Independent reader for these fixtures: inline and physical ShortADs."""
    raw = image.read_bytes()
    validate_root_fids(raw)
    def body(fe):
        assert u16(raw, fe) == 261
        size = u64(raw, fe + 56)
        base = fe + 176 + u32(raw, fe + 168)
        ad = u32(raw, fe + 172)
        kind = u16(raw, fe + 34) & 7
        assert size <= 32 * MIB
        if kind == 3:
            assert ad == size and base + size <= fe + B
            return raw[base:base + size]
        assert kind == 0 and ad % 8 == 0
        pieces = []
        for pos in range(base, base + ad, 8):
            length, lba = struct.unpack_from("<II", raw, pos)
            assert length < 0x40000000
            at = (PARTITION + lba) * B
            assert at + length <= len(raw)
            pieces.append(raw[at:at + length])
        content = b"".join(pieces)
        assert len(content) == size
        return content
    directory = body((PARTITION + 1) * B)
    result = {}
    at = 0
    while at < len(directory):
        assert u16(directory, at) == 257
        flags = directory[at + 18]
        length = directory[at + 19]
        implementation = u16(directory, at + 36)
        label = directory[at + 38 + implementation:at + 38 + implementation + length]
        lba = u32(directory, at + 24)
        at += (38 + implementation + length + 3) & ~3
        if flags & 0x0c:
            continue
        assert not flags & 2 and label[0] == 8
        name = label[1:].decode("ascii")
        assert name not in result
        result[name] = body((PARTITION + lba) * B)
    return result


def make_native(seed):
    blocks = 16384
    raw = bitmap_image()
    raw.extend(bytes((PARTITION + blocks + 4) * B - len(raw)))
    pd = 260 * B
    p32(raw, pd + 192, blocks)
    bitmap_bytes = (blocks + 7) // 8
    bitmap_length = 24 + bitmap_bytes
    bitmap_sectors = (bitmap_length + B - 1) // B
    p32(raw, pd + 64, bitmap_length)
    update_tag(raw, pd, 16)
    at = (PARTITION + BITMAP_LOGICAL) * B
    bits = bytearray(b"\xff" * bitmap_bytes)
    for i in (0, 1, 2, *range(BITMAP_LOGICAL, BITMAP_LOGICAL + bitmap_sectors)):
        bits[i // 8] &= ~(1 << (i % 8))
    p32(raw, at + 16, blocks)
    p32(raw, at + 20, bitmap_bytes)
    raw[at + 24:at + 24 + bitmap_bytes] = bits
    update_tag(raw, at, bitmap_length, BITMAP_LOGICAL)
    lvid = INTEGRITY_LBA * B
    p32(raw, lvid + 80, sum(b.bit_count() for b in bits))
    p32(raw, lvid + 84, blocks)
    update_tag(raw, lvid, 88, INTEGRITY_LBA)
    # Normalize the synthetic root's legacy FID tag before running the
    # independent CRC/location validator (the old fixture omitted the CRC).
    root_fe = (PARTITION + 1) * B
    fid_length = u32(raw, root_fe + 172)
    update_tag(raw, root_fe + 176, fid_length, 1)
    update_tag(raw, root_fe, 176 + fid_length, 1)
    seed.write_bytes(raw)
    assert native_items(seed) == {"hello": b"world"}


def make_bridge(root):
    # Shared ISO/UDF single-extent file plus a large untouched ISO-only file.
    # The UDF partition covers the target and its metadata, not the ISO-only
    # payload. The original descriptors and boot sectors must be byte exact.
    raw = descriptor_bridge(boot=True, boot_count=4)
    assert len(raw) == 600 * B
    size = 256 * MIB
    target_lba = len(raw) // B
    keep_lba = target_lba + size // B
    final_lba = keep_lba + size // B
    p32(raw, 260 * B + 192, keep_lba - PARTITION)
    update_tag(raw, 260 * B, 16)
    fe = 302 * B
    p64(raw, fe + 56, size)
    p64(raw, fe + 64, size // B)
    p32(raw, fe + 176, size)
    p32(raw, fe + 180, target_lba - PARTITION)
    update_tag(raw, fe, 184, 2)
    directory = (iso_record(20, B, 2, b"\0") + iso_record(20, B, 2, b"\1") +
                 iso_record(target_lba, size, 0, b"hello;1") +
                 iso_record(keep_lba, size, 0, b"KEEP.BIN;1"))
    raw[20 * B:21 * B] = directory.ljust(B, b"\0")
    both(raw, 16 * B + 80, final_lba)
    seed = root / "seed.iso"
    incoming = root / "incoming"
    incoming.mkdir()
    exact = hashlib.sha256(raw)
    with (incoming / "hello").open("wb") as out:
        target = payload(out, size, 0xA7, exact)
    with seed.open("wb") as out:
        out.write(raw)
        old = payload(out, size, 0x39)
        keep = payload(out, size, 0xC5, exact)
    assert old != target
    assert iso_extract_hash(seed, "hello") == old
    assert iso_extract_hash(seed, "KEEP.BIN") == keep
    return seed, incoming, exact.hexdigest(), target, keep


def operation(runner, plugin, image, incoming, names, env):
    rc = run(runner, plugin, image, "pack", incoming, *names, env=env)
    if rc.splitlines()[-1] != "0":
        log = Path(env["LOCALAPPDATA"]) / "ISO-WCX" / "Logs" / "edit-errors.log"
        if log.exists():
            print(log.read_text(errors="replace")[-6000:], flush=True)
        raise AssertionError("WCX result: " + rc)


def paired(case, seed, incoming, names, plugins, labels, runner, env, verify):
    original = digest(seed)
    samples = {k: [] for k in labels}
    a, b = labels
    for order in ((a, b), (b, a), (a, b), (b, a)):
        for label in order:
            work = case / ("work" + seed.suffix)
            shutil.copyfile(seed, work)
            sec, _ = timed(lambda: operation(runner, plugins[label], work,
                                             incoming, names, env))
            verify(work)
            assert not list(case.glob(".iso-wcx-edit-*"))
            samples[label].append(sec)
            print("PAIRED", case.name, label, round(sec, 3), flush=True)
            work.unlink()
    assert digest(seed) == original
    return comparison(samples, a, b)


def main(b35, b36, b37, runner, inspector, root, output):
    root.mkdir()
    plugins = dict(zip(COMMITS, (b35, b36, b37)))
    result = {
        "source_commits": COMMITS,
        "plugin_sha256": {k: digest(v) for k, v in plugins.items()},
        "benchmark_commit": os.environ.get("GITHUB_SHA"),
        "method": "four balanced alternating pairs; copy and verification excluded",
        "scope": "actual WCX PackFilesW, same runner; synthetic fixtures",
        "limitations": "OS cache not flushed; no TC GUI or SMB; no historical stable",
        "results": {},
    }
    assert len(set(result["plugin_sha256"].values())) == 3
    env = os.environ.copy()
    env["LOCALAPPDATA"] = str(root / "logs")
    env["ISO_WCX_ISO_FORCE_BUFFERED_STAGE"] = "1"
    env["ISO_WCX_UDF_FORCE_SPARSE_STAGE"] = "1"
    env.pop("ISO_WCX_ISO_FORCE_REBUILD", None)
    def save():
        output.write_text(json.dumps(result, indent=2), encoding="utf-8")
    try:
        assert shutil.disk_usage(root).free >= 5 * 1024**3
        bridge = root / "bridge"
        bridge.mkdir()
        seed, incoming, exact, target, keep = make_bridge(bridge)
        def verify_bridge(work):
            assert work.stat().st_size == seed.stat().st_size
            assert digest(work) == exact
            assert iso_extract_hash(work, "hello") == target
            assert iso_extract_hash(work, "KEEP.BIN") == keep
            listing = run(inspector, work, env=env)
            assert f"FILE {target[0]} hello" in listing, listing
        result["results"]["bridge_replace"] = paired(
            bridge, seed, incoming, ["hello"], plugins, ("B35", "B36"),
            runner, env, verify_bridge)
        result["results"]["bridge_replace"].update(
            image_bytes=seed.stat().st_size, replacement_bytes=target[0],
            exact_sha256=exact)
        save()
        shutil.rmtree(bridge)
        native = root / "native"
        native.mkdir()
        seed = native / "seed.udf"
        make_native(seed)
        incoming = native / "incoming"
        incoming.mkdir()
        data = {}
        for i in range(COUNT):
            name = f"F{i:04d}.BIN"
            marker = f"{i:08X}".encode()
            # Mix embedded, empty and multi-block file payloads.
            body = b"" if i % 16 == 0 else marker * (1025 if i % 8 == 0 else 3)
            data[name] = body
            (incoming / name).write_bytes(body)
        def verify_native(work):
            assert native_items(work) == {"hello": b"world", **data}
            assert work.stat().st_size == seed.stat().st_size
        result["results"]["udf_create"] = paired(
            native, seed, incoming, list(data), plugins, ("B36", "B37"),
            runner, env, verify_native)
        result["results"]["udf_create"]["file_count"] = COUNT
        save()
        # One shared pristine populated image for the replacement comparison.
        populated = native / "populated.udf"
        shutil.copyfile(seed, populated)
        operation(runner, b36, populated, incoming, list(data), env)
        verify_native(populated)
        for name, body in list(data.items()):
            data[name] = body[::-1]
            (incoming / name).write_bytes(data[name])
        result["results"]["udf_replace"] = paired(
            native, populated, incoming, list(reversed(data)), plugins,
            ("B36", "B37"), runner, env, verify_native)
        result["results"]["udf_replace"]["file_count"] = COUNT
        save()
        print(json.dumps(result, indent=2), flush=True)
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    if len(sys.argv) != 8:
        raise SystemExit("expected B35 B36 B37 runner inspector workspace report")
    main(*(Path(p).resolve() for p in sys.argv[1:]))
