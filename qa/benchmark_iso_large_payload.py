"""Measure large, same-size ISO replacements through the real WCX API.

Compare forced rebuild and transactional extent patch on the same source
commit. Keep fixture copies, hashing and independent readback outside timing.
No bootability or real Total Commander GUI claim is made by this benchmark.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from benchmark_fast_engines import (
    B, GIB, MIB, both, comparison, digest, fixture, iso_extract_hash,
    iso_record, run, timed,
)


def payload(out, size, marker, full_hash=None):
    h = hashlib.sha256()
    base = bytes([marker]) * MIB
    for offset in range(0, size, MIB):
        prefix = offset.to_bytes(8, "little")
        chunk = (prefix + base[len(prefix):])[:min(MIB, size-offset)]
        out.write(chunk)
        h.update(chunk)
        if full_hash is not None:
            full_hash.update(chunk)
    return size, h.hexdigest()


def clone_probe(probe, seed, stage):
    elapsed, proc = timed(lambda: subprocess.run(
        [str(probe), str(seed), str(stage)], capture_output=True,
        text=True, timeout=300, check=False))
    if proc.returncode not in (0, 2):
        raise RuntimeError("Clone probe failed: " + proc.stdout + proc.stderr)
    supported = proc.returncode == 0
    if supported:
        assert stage.stat().st_size == seed.stat().st_size
        baseline = digest(seed)
        assert digest(stage) == baseline
        # Mutate the cloned prefix AND the normally copied short tail.
        with stage.open("r+b") as stream:
            for offset in (65536, seed.stat().st_size - 1):
                stream.seek(offset)
                original = stream.read(1)
                assert original
                stream.seek(offset)
                stream.write(bytes([original[0] ^ 255]))
        assert digest(seed) == baseline, "clone modified original seed"
        stage.unlink()
    else:
        assert not stage.exists(), "failed clone leaked stage"
    print("BENCH CLONE PROBE", proc.stdout.strip(), flush=True)
    return {"supported_on_fixture_volume": supported,
            "probe_elapsed_seconds_including_process_start": elapsed,
            "fixture_bytes": seed.stat().st_size,
            "unaligned_tail_bytes": seed.stat().st_size % 65536,
            "byte_exact_and_isolation_verified": supported,
            "note": "Independent production helper probe; not WCX route instrumentation."}


def benchmark(plugin, runner, root, output, probe=None):
    root.mkdir()
    try:
        assert shutil.disk_usage(root).free >= 12 * GIB, "need 12 GiB free"
        raw = fixture()
        assert len(raw) % B == 0
        target_size = GIB
        untouched_size = GIB
        target_lba = len(raw) // B
        untouched_lba = target_lba + target_size // B
        directory = iso_record(20, B, 2, b"\0") + iso_record(20, B, 2, b"\1")
        directory += iso_record(target_lba, target_size, 0, b"TARGET.BIN;1")
        directory += iso_record(untouched_lba, untouched_size, 0, b"KEEP.BIN;1")
        raw[20*B:21*B] = bytes(B)
        raw[20*B:20*B+len(directory)] = directory
        both(raw, 16*B+80, untouched_lba + untouched_size // B)
        seed = root / "seed.iso"
        incoming = root / "incoming"
        incoming.mkdir()
        expected_whole = hashlib.sha256(raw)
        with (incoming / "TARGET.BIN").open("wb") as f:
            expected_target = payload(f, target_size, 0xA7, expected_whole)
        with seed.open("wb") as f:
            f.write(raw)
            old_target = payload(f, target_size, 0x39)
            expected_keep = payload(f, untouched_size, 0xC5, expected_whole)
        assert old_target != expected_target
        assert iso_extract_hash(seed, "TARGET.BIN") == old_target
        assert iso_extract_hash(seed, "KEEP.BIN") == expected_keep
        expected_exact = expected_whole.hexdigest()
        result = {
            "scope": "actual x64 WCX exports, not Total Commander GUI",
            "source_commit": os.environ.get("GITHUB_SHA"),
            "fixture_bytes": seed.stat().st_size,
            "replacement_bytes": target_size,
            "unchanged_bytes": untouched_size,
            "method": "3 alternating pairs for each staging setting, fresh copies",
            "limitations": "Synthetic ISO; OS disk cache not flushed; same build, not older Stable",
            "results": {},
        }
        if probe is not None:
            result["clone_probe"] = clone_probe(probe, seed, root / "probe-stage.iso")
            output.write_text(json.dumps(result, indent=2), encoding="utf-8")
        for storage in ("forced_buffered", "default_auto"):
            samples = {"rebuild": [], "extent_patch": []}
            for order in (("rebuild", "extent_patch"), ("extent_patch", "rebuild"),
                          ("rebuild", "extent_patch")):
                for mode in order:
                    work = root / "work.iso"
                    shutil.copyfile(seed, work)
                    env = os.environ.copy()
                    env.pop("ISO_WCX_ISO_FORCE_REBUILD", None)
                    env.pop("ISO_WCX_ISO_FORCE_BUFFERED_STAGE", None)
                    if storage == "forced_buffered":
                        env["ISO_WCX_ISO_FORCE_BUFFERED_STAGE"] = "1"
                    if mode == "rebuild":
                        env["ISO_WCX_ISO_FORCE_REBUILD"] = "1"
                    sec, rc = timed(lambda: run(
                        runner, plugin, work, "pack", incoming, "TARGET.BIN", env=env))
                    assert rc.splitlines()[-1] == "0", rc
                    assert iso_extract_hash(work, "TARGET.BIN") == expected_target
                    assert iso_extract_hash(work, "KEEP.BIN") == expected_keep
                    if mode == "extent_patch":
                        assert work.stat().st_size == seed.stat().st_size
                        assert digest(work) == expected_exact
                    else:
                        assert work.stat().st_size > seed.stat().st_size, "expected rebuild route"
                    work.unlink()
                    samples[mode].append(sec)
                    print("BENCH ISO LARGE", storage, mode, round(sec, 3), flush=True)
            result["results"][storage] = comparison(samples, "rebuild", "extent_patch")
            output.write_text(json.dumps(result, indent=2), encoding="utf-8")
        print(json.dumps(result, indent=2), flush=True)
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    benchmark(*(Path(p).resolve() for p in sys.argv[1:]))
