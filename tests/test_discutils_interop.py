#!/usr/bin/env python3
"""Test-only three-way interoperability: DiscUtils, native ISO-WCX, QEMU.
No mount, host disk, runtime dependency or change to production archive code.
"""
import hashlib
import pathlib
import statistics
import subprocess
import sys
import tempfile
import time

from test_dynamic_vhd_edit import partitioned

def run(*args):
    result = subprocess.run([str(x) for x in args], capture_output=True,
                            check=False, timeout=180)
    if result.returncode:
        raise RuntimeError(f"{args}: exit {result.returncode}: {result.stderr[-4000:]!r}")
    return result.stdout

def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()

def timing(command, expected):
    samples = []
    for _ in range(3):
        start = time.perf_counter()
        actual = run(*command)
        samples.append(time.perf_counter() - start)
        if actual != expected:
            raise AssertionError("Extraction byte mismatch")
    return 1000 * statistics.median(samples)

def main(qemu, probe, fat, editor, fixtures):
    managed = ["dotnet", str(probe)]
    formats = {"vhd": "vpc", "vhdx": "vhdx", "vdi": "vdi", "vmdk": "vmdk"}
    with tempfile.TemporaryDirectory(prefix="discutils-interop-") as tmp:
        root = pathlib.Path(tmp)
        # Independent QEMU verifies the entire virtual content after DiscUtils
        # created and changed sparse/fixed blocks in its managed self-test.
        for extension, fmt in formats.items():
            for mode in (["dynamic"] if extension == "vmdk" else ["dynamic", "fixed"]):
                key = f"{extension}-{mode}"
                image = fixtures / f"{key}.{extension}"
                expected = fixtures / f"{key}.raw"
                decoded = root / f"{key}-qemu.raw"
                run(qemu, "convert", "-f", fmt, "-O", "raw", image, decoded)
                if sha(decoded) != sha(expected):
                    raise AssertionError(f"QEMU complete logical SHA256 mismatch: {key}; decoded size {decoded.stat().st_size}, expected size {expected.stat().st_size}")
                decoded.unlink()
                print("PASS QEMU full logical readback", key, flush=True)

        # Native FAT editor modifies QEMU-authored VHD and VHDX. DiscUtils
        # must extract the modified file, then agree with QEMU on all sectors.
        raw = partitioned(root, "fat16")
        payload = root / "payload.bin"
        payload.write_bytes(b"DiscUtils independent readback " * 10000)
        expected = payload.read_bytes()
        for extension, mode, opts in [
            ("vhd", "dynamic", "subformat=dynamic,force_size=on"),
            ("vhdx", "fixed", "subformat=fixed"),
        ]:
            fmt = formats[extension]
            image = root / f"native-write.{extension}"
            run(qemu, "convert", "-S", "0", "-f", "raw", "-O", fmt,
                "-o", opts, raw, image)
            run(*managed, "check", image, raw)
            run(editor, image, "add", "partition1/PROBE.BIN", payload)
            native_command = [fat, "cat", image, "1", "PROBE.BIN"]
            discutils_command = [*managed, "fat-cat", image, "PROBE.BIN"]
            native_ms = timing(native_command, expected)
            managed_ms = timing(discutils_command, expected)
            decoded = root / f"native-write-{extension}.raw"
            run(qemu, "convert", "-f", fmt, "-O", "raw", image, decoded)
            print(run(*managed, "check", image, decoded).decode().strip())
            if run(fat, "cat", decoded, "1", "PROBE.BIN") != expected:
                raise AssertionError("QEMU-decoded native edit payload mismatch")
            print(f"PASS {extension} native write / DiscUtils read / QEMU decode; "
                  f"median wall time including process startup: native={native_ms:.1f} ms "
                  f"DiscUtils={managed_ms:.1f} ms", flush=True)

if __name__ == "__main__":
    if len(sys.argv) != 6:
        raise SystemExit("usage: test_discutils_interop.py QEMU PROBE_DLL FAT EDITOR FIXTURES")
    main(*(pathlib.Path(a).resolve() for a in sys.argv[1:]))
