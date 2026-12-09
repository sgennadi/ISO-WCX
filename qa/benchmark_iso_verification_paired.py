"""Same-runner B34/B35 actual WCX API comparison, forced buffered path.

Four balanced alternating pairs for each fixture, fresh source copies.
Independent full-image SHA-256 and both file hashes outside the timer.
Synthetic ISO only; not a real Total Commander GUI or network-storage test.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys

from benchmark_fast_engines import (
    B, GIB, both, comparison, digest, fixture, iso_extract_hash,
    iso_record, run, timed,
)
from benchmark_iso_large_payload import payload

COMMITS = {"B34": "2b7752dbc85a082ccb3b6175127c813090f9a47c", "B35": "93ee0d41272165f10eee1369322b655815d994e0"}


def make_fixture(root, target_size):
    raw = fixture()
    assert len(raw) % B == 0
    # Small and large replacement both retain a valid 2 GiB untouched extent.
    keep_size = 2 * GIB if target_size == 5 else GIB
    target_lba = len(raw) // B
    target_padded = (target_size + B - 1) // B * B
    keep_lba = target_lba + target_padded // B
    records = iso_record(20, B, 2, b"\0") + iso_record(20, B, 2, b"\1")
    records += iso_record(target_lba, target_size, 0, b"TARGET.BIN;1")
    records += iso_record(keep_lba, keep_size, 0, b"KEEP.BIN;1")
    raw[20*B:21*B] = bytes(B)
    raw[20*B:20*B+len(records)] = records
    both(raw, 16*B+80, keep_lba + keep_size // B)
    seed = root / "seed.iso"
    incoming = root / "incoming"
    incoming.mkdir()
    expected = hashlib.sha256(raw)
    padding = bytes(target_padded - target_size)
    with (incoming / "TARGET.BIN").open("wb") as out:
        if target_size == 5:
            out.write(b"RENEW")
            expected.update(b"RENEW")
            target = (5, hashlib.sha256(b"RENEW").hexdigest())
        else:
            target = payload(out, target_size, 0xA7, expected)
    expected.update(padding)
    with seed.open("wb") as out:
        out.write(raw)
        if target_size == 5:
            out.write(b"HELLO")
        else:
            payload(out, target_size, 0x39)
        out.write(padding)
        keep = payload(out, keep_size, 0xC5, expected)
    assert iso_extract_hash(seed, "KEEP.BIN") == keep
    assert iso_extract_hash(seed, "TARGET.BIN") != target
    return seed, incoming, expected.hexdigest(), target, keep


def benchmark(b34, b35, runner, root, output):
    root.mkdir()
    try:
        assert shutil.disk_usage(root).free >= 12 * GIB, "need 12 GiB free"
        plugins = {"B34": b34, "B35": b35}
        result = {
            "source_commits": COMMITS,
            "plugin_sha256": {k: digest(p) for k, p in plugins.items()},
            "benchmark_commit": os.environ.get("GITHUB_SHA"),
            "scope": "actual x64 WCX API, same runner, same build flags",
            "storage_mode": "forced buffered in both versions",
            "method": "4 alternating pairs per fixture; full independent readback outside timing",
            "limitations": "synthetic fixtures; OS disk cache not flushed; no TC GUI or SMB claim",
            "results": {},
        }
        assert result["plugin_sha256"]["B34"] != result["plugin_sha256"]["B35"]
        env = os.environ.copy()
        env.pop("ISO_WCX_ISO_FORCE_REBUILD", None)
        env["ISO_WCX_ISO_FORCE_BUFFERED_STAGE"] = "1"
        for name, size in (("small", 5), ("large", GIB)):
            case = root / name
            case.mkdir()
            seed, incoming, exact, target, keep = make_fixture(case, size)
            seed_hash = digest(seed)
            samples = {"B34": [], "B35": []}
            for order in (("B34", "B35"), ("B35", "B34"),
                          ("B34", "B35"), ("B35", "B34")):
                for label in order:
                    image = case / "work.iso"
                    shutil.copyfile(seed, image)
                    sec, rc = timed(lambda: run(runner, plugins[label],
                        image, "pack", incoming, "TARGET.BIN", env=env))
                    assert rc.splitlines()[-1] == "0", rc
                    assert image.stat().st_size == seed.stat().st_size
                    assert digest(image) == exact
                    assert iso_extract_hash(image, "TARGET.BIN") == target
                    assert iso_extract_hash(image, "KEEP.BIN") == keep
                    assert not list(case.glob(".iso-wcx-edit-*"))
                    image.unlink()
                    samples[label].append(sec)
                    print("PAIRED ISO", name, label, round(sec, 3), flush=True)
            assert digest(seed) == seed_hash
            summary = comparison(samples, "B34", "B35")
            summary["fixture_bytes"] = seed.stat().st_size
            summary["replacement_bytes"] = size
            summary["independent_full_image_sha256"] = exact
            result["results"][name] = summary
            output.write_text(json.dumps(result, indent=2), encoding="utf-8")
            shutil.rmtree(case)
        print(json.dumps(result, indent=2), flush=True)
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    if len(sys.argv) != 6:
        raise SystemExit("expected B34 B35 runner workspace report")
    benchmark(*(Path(p).resolve() for p in sys.argv[1:]))
