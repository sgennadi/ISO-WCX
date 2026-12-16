#!/usr/bin/env python3
"""Test-only three-way interoperability: DiscUtils, native ISO-WCX, QEMU.
No mount, host disk, runtime dependency or change to production archive code.
"""
import hashlib
import json
import pathlib
import shutil
import statistics
import struct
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

def decode(qemu, fmt, image, decoded):
    if fmt != "vpc":
        run(qemu, "convert", "-f", fmt, "-O", "raw", image, decoded)
        return
    # DiscUtils writes creator "dutl", which QEMU 8.2 treats as legacy
    # CHS geometry by default. The reference uses the footer current_size.
    with image.open("rb") as stream:
        stream.seek(-512, 2)
        footer = stream.read(512)
    if len(footer) != 512 or footer[:8] != b"conectix":
        raise AssertionError("Missing VHD footer")
    current = int.from_bytes(footer[48:56], "big")
    chs = int.from_bytes(footer[56:58], "big") * footer[58] * footer[59] * 512
    auto = json.loads(run(qemu, "info", "-f", fmt, "--output=json", image))
    if current <= 0 or current % 512 or auto["virtual-size"] not in (current, chs):
        raise AssertionError(f"Unexpected VHD capacity: {auto}")
    print(f"VHD geometry {image.name}: creator={footer[28:32]!r}, "
          f"default={auto['virtual-size']}, CHS={chs}, current_size={current}",
          flush=True)
    escaped = str(image).replace(",", ",,")
    opts = f"driver=vpc,file.driver=file,file.filename={escaped},force_size_calc=current_size"
    run(qemu, "convert", "--image-opts", "-O", "raw", opts, decoded)
    if decoded.stat().st_size != current:
        raise AssertionError("QEMU did not honor VHD current_size")


def verify_ntfs(qemu, fixtures, root):
    expected = "Independent NTFS edit: שלום данные".encode("utf-8")
    for extension, scheme, fmt in (("vhdx", "gpt", "vhdx"), ("vhd", "mbr", "vpc")):
        image = fixtures / f"ntfs-{scheme}.{extension}"
        decoded = root / f"ntfs-{scheme}-decoded.raw"
        decode(qemu, fmt, image, decoded)
        table = json.loads(run("sfdisk", "--json", decoded))["partitiontable"]
        if table["label"] != ("dos" if scheme == "mbr" else "gpt"):
            raise AssertionError(f"Wrong independent partition scheme: {table}")
        parts = table["partitions"]
        if len(parts) != 1 or table["unit"] != "sectors":
            raise AssertionError(f"Unexpected independent partition table: {table}")
        sector = table["sectorsize"]
        start, size = parts[0]["start"] * sector, parts[0]["size"] * sector
        if not (0 < start < decoded.stat().st_size and
                0 < size <= decoded.stat().st_size - start):
            raise AssertionError("Partition outside decoded disk")
        volume = root / f"ntfs-{scheme}-partition.img"
        with decoded.open("rb") as source, volume.open("xb") as target:
            source.seek(start)
            remaining = size
            while remaining:
                data = source.read(min(remaining, 1024 * 1024))
                if not data:
                    raise AssertionError("Unexpected EOF in partition")
                target.write(data)
                remaining -= len(data)
        # Independent libntfs-3g, no mount and no forced dirty-volume access.
        actual = run("ntfscat", volume, "/Reports/KEEP.TXT")
        if actual != expected:
            raise AssertionError(f"Independent NTFS payload mismatch: {scheme}")
        if run("ntfscat", "-n", "Audit", volume, "/Reports/KEEP.TXT") != b"iso-wcx-stream":
            raise AssertionError(f"NTFS named stream not preserved: {scheme}")
        names = {name.strip() for name in
                 run("ntfsls", "-p", "/Reports", volume).decode("utf-8").splitlines()}
        if "KEEP.TXT" not in names or any("Unicode-" in name for name in names):
            raise AssertionError(f"Independent NTFS deletion/listing mismatch: {names!r}")
        print(f"PASS independent NTFS {scheme.upper()} QEMU/sfdisk/ntfs-3g "
              f"sha256={hashlib.sha256(actual).hexdigest()}", flush=True)
        volume.unlink()
        decoded.unlink()


def compare_large_native(native_reader, image, raw, decoded, capacity):
    # Both references have already passed the whole-image hash check.
    # Corrupt only the disposable QEMU output, leaving the source intact.
    before = sha(image)
    run(native_reader, "--compare-5gib", image, raw)
    with decoded.open("r+b") as stream:
        stream.seek(capacity - 1)
        last = stream.read(1)
        if last != b"\x77":
            raise AssertionError("Unexpected last byte in decoded VHDX")
        stream.seek(capacity - 1)
        stream.write(b"\x76")
    result = subprocess.run([native_reader, "--compare-5gib", image, decoded],
                            capture_output=True, timeout=180)
    diagnostic = f"VHDX compare: byte mismatch at {capacity - 1}".encode()
    if result.returncode != 1 or result.stderr.strip() != diagnostic:
        raise AssertionError(f"Wrong final-byte comparison result: {result!r}")
    if sha(image) != before:
        raise AssertionError("Native comparison modified the 5-GiB VHDX")
    print(f"PASS native full {capacity} bytes, final-byte mismatch at {capacity - 1}, "
          "source unchanged", flush=True)


def verify_large_vhdx(qemu, managed, native_reader, root):
    """Cross the 32-bit byte-offset boundary without allocating a dense disk."""
    gib = 1024 ** 3
    boundary = 4 * gib
    capacity = 5 * gib
    raw = root / "large-reference.raw"
    image = root / "large-dynamic.vhdx"
    decoded = root / "large-decoded.raw"
    seeds = [(0, 4096, 0x11), (boundary - 4096, 4096, 0x33),
             (boundary + 8192, 4096, 0x44), (capacity - 4096, 4096, 0x77)]
    with raw.open("xb") as stream:
        stream.truncate(capacity)
        for offset, length, value in seeds:
            stream.seek(offset)
            stream.write(bytes([value]) * length)
    print(run(*managed, "create", raw, image, "dynamic").decode().strip(), flush=True)
    print(run(*managed, "check", image, raw).decode().strip(), flush=True)
    for offset, length, value in seeds:
        run(native_reader, image, offset, length, value)
    # Reopen and edit with DiscUtils. Construct expected bytes separately.
    run(*managed, "large-vhdx-patch", image)
    patches = [(boundary - 137, 8192, 0xa5),
               (boundary + 256 * 1024 ** 2 + 7, 4096, 0x5a)]
    with raw.open("r+b") as stream:
        for offset, length, value in patches:
            stream.seek(offset)
            stream.write(bytes([value]) * length)
    print(run(*managed, "check", image, raw).decode().strip(), flush=True)
    probes = [(0, 4096, 0x11), (2 * gib, 4096, 0),
              (boundary - 4096, 4096 - 137, 0x33),
              (boundary + 8192 - 137, 137, 0),
              (boundary + 8192, 4096, 0x44),
              (patches[1][0] - 7, 7, 0),
              (patches[1][0] + patches[1][1], 512, 0),
              (capacity - 4096, 4096, 0x77)]
    for offset, length, value in probes + patches:
        run(native_reader, image, offset, length, value)
    decode(qemu, "vhdx", image, decoded)
    expected = sha(raw)
    if decoded.stat().st_size != capacity or sha(decoded) != expected:
        raise AssertionError("Large VHDX independent whole-disk SHA256 mismatch")
    compare_large_native(native_reader, image, raw, decoded, capacity)
    print(f"PASS 5-GiB dynamic VHDX: DiscUtils write, native read, QEMU "
          f"complete logical SHA256={expected}; physical={image.stat().st_size}",
          flush=True)
    decoded.unlink()
    image.unlink()
    raw.unlink()


def overlay_generated_avhdx(path, logical):
    """Apply one known 64 MiB fixture in memory. Never follow a parent locator."""
    from test_native_vhdx import (GUID_BAT, GUID_METADATA, GUID_PARAMS, GUID_PARENT,
                                  GUID_SECTOR, GUID_SIZE, MIB, REGION_A, REGION_B, crc32c)

    if len(logical) != 64 * MIB or not 4 * MIB <= path.stat().st_size <= 256 * MIB:
        raise AssertionError("Unexpected AVHDX fixture size")
    data = memoryview(path.read_bytes())

    def span(buf, offset, size):
        if offset < 0 or size <= 0 or offset + size > len(buf):
            raise AssertionError(f"AVHDX extent outside fixture: {offset}, {size}")
        return buf[offset:offset + size]

    def entries(buf, start, count, layout):
        result = {}
        if count > (len(buf) - start) // 32:
            raise AssertionError("AVHDX directory overflow")
        for i in range(count):
            pos = start + i * 32
            key = bytes(buf[pos:pos + 16])
            if key in result:
                raise AssertionError("Duplicate AVHDX directory item")
            result[key] = struct.unpack_from(layout, buf, pos + 16)
        return result

    table = bytearray(span(data, REGION_A, 65536))
    if (data[:8] != b"vhdxfile" or table[:4] != b"regi" or
            table != span(data, REGION_B, 65536)):
        raise AssertionError("Inconsistent AVHDX region tables")
    checksum, count = struct.unpack_from("<II", table, 4)
    table[4:8] = bytes(4)
    if checksum != crc32c(table):
        raise AssertionError("AVHDX region table checksum mismatch")
    regions = entries(table, 16, count, "<QI")
    bat = span(data, *regions[GUID_BAT])
    metadata = span(data, *regions[GUID_METADATA])
    items = entries(metadata[:65536], 32, struct.unpack_from("<H", metadata, 10)[0], "<II")
    if metadata[:8] != b"metadata" or GUID_PARENT not in items:
        raise AssertionError("Missing AVHDX parent metadata")
    block, flags = struct.unpack("<II", span(metadata, *items[GUID_PARAMS]))
    sector, = struct.unpack("<I", span(metadata, *items[GUID_SECTOR]))
    size, = struct.unpack("<Q", span(metadata, *items[GUID_SIZE]))
    if (not flags & 2 or size != len(logical) or sector != 512 or
            not MIB <= block <= 256 * MIB or block & (block - 1)):
        raise AssertionError("Unexpected AVHDX geometry")

    # At 512 bytes per sector one 1 MiB bitmap covers 4 GiB. These
    # generated disks occupy a single chunk, including its padded BAT.
    ratio = (8 * MIB * sector) // block

    def entry(index):
        value, = struct.unpack_from("<Q", bat, 8 * index)
        return value & 7, (value >> 20) * MIB

    copied = 0
    bitmap_offset = None
    for index, start in enumerate(range(0, size, block)):
        state, offset = entry(index)
        if state == 0:  # Inherit the entire block.
            continue
        length = min(block, size - start)
        payload = span(data, offset, length)
        if state == 6:
            logical[start:start + length] = payload
            copied += length // sector
            continue
        bitmap_state, bitmap_offset = entry(ratio)
        if state != 7 or bitmap_state != 6:
            raise AssertionError(f"Unexpected AVHDX BAT states {state}, {bitmap_state}")
        bitmap = span(data, bitmap_offset, MIB)
        for pos in range(0, length, sector):
            bit = (start + pos) // sector
            if bitmap[bit // 8] & (1 << (bit % 8)):
                logical[start + pos:start + pos + sector] = payload[pos:pos + sector]
                copied += 1
    return copied, bitmap_offset


def check_avhdx_inheritance(managed, layer, root, bitmap_offset, offset, parent, expected, copied):
    """Drop a single sector from a disposable copy and verify the exact fallback."""
    if bitmap_offset is None or offset % 512:
        raise AssertionError("Expected bitmap-backed, sector-aligned fixture edit")
    sector = offset // 512
    mask = 1 << (sector % 8)
    inherited = parent[offset:offset + 512]
    if inherited == expected[offset:offset + 512]:
        raise AssertionError("Fixture does not distinguish inherited and written sectors")

    # Keep the disposable sibling beside the generated parents for relative
    # locators. The test-only managed check command opens .vhdx read-only.
    with tempfile.NamedTemporaryFile(dir=layer.parent, suffix=".vhdx") as stream:
        altered = pathlib.Path(stream.name)
        with layer.open("rb") as source:
            shutil.copyfileobj(source, stream)
        position = bitmap_offset + sector // 8
        stream.seek(position)
        value = stream.read(1)[0]
        if not value & mask:
            raise AssertionError(f"Expected allocated sector {sector} in {layer.name}")
        stream.seek(position)
        stream.write(bytes([value & ~mask]))
        stream.flush()

        digest = sha(altered)
        count, _ = overlay_generated_avhdx(altered, parent)
        if count != copied - 1 or parent[offset:offset + 512] != inherited:
            raise AssertionError(f"{layer.name} failed to inherit sector {sector}")
        # Compare every other byte against the intact logical disk.
        view = memoryview(parent)
        ref = memoryview(expected)
        end = offset + 512
        if view[:offset] != ref[:offset] or view[end:] != ref[end:]:
            raise AssertionError(f"{layer.name} changed bytes outside sector {sector}")
        with tempfile.NamedTemporaryFile(dir=root, suffix=".raw") as raw:
            raw.write(view)
            raw.flush()
            run(*managed, "check", altered, raw.name)
        if sha(altered) != digest:
            raise AssertionError("Readback changed the modified AVHDX copy")
    print(f"PASS {layer.name} cleared bitmap sector {sector} at byte {offset}, "
          "DiscUtils and Python agree on inherited bytes and all other sectors", flush=True)


def verify_avhdx_chain(qemu, managed, fixtures, root):
    base, child, leaf = (fixtures / name for name in ("base.vhdx", "child.avhdx", "leaf.avhdx"))
    hashes = {path: sha(path) for path in (base, child, leaf)}
    raw = root / "chain-base.raw"
    decode(qemu, "vhdx", base, raw)
    mib = 1024 ** 2
    if raw.stat().st_size != 64 * mib:
        raise AssertionError("Unexpected QEMU base capacity")
    actual = bytearray(raw.read_bytes())
    expected = actual.copy()
    for layer, probe, changes in (
        (child, 17 * mib, [(509, 1027, 0x51), (17 * mib, 512, 0xbe)]),
        (leaf, 1024, [(1024, 512, 0x73), (len(actual) - 513, 513, 0x19)]),
    ):
        for offset, length, value in changes:
            expected[offset:offset + length] = bytes([value]) * length
        parent = actual.copy()
        copied, bitmap_offset = overlay_generated_avhdx(layer, actual)
        if actual != expected:
            first = next(i for i, (a, b) in enumerate(zip(actual, expected)) if a != b)
            raise AssertionError(f"{layer.name} independent overlay mismatch at {first}")
        print(f"PASS independent {layer.name} full {len(actual)} bytes, "
              f"{copied} sectors supplied by layer, sha256={hashlib.sha256(actual).hexdigest()}",
              flush=True)
        check_avhdx_inheritance(managed, layer, root, bitmap_offset, probe, parent, expected, copied)
    if any(sha(path) != digest for path, digest in hashes.items()):
        raise AssertionError("Independent chain verification changed a fixture")
    print("PASS independent AVHDX base, child and leaf hashes unchanged", flush=True)


def verify_advanced_vhdx(native_reader, fixtures, root):
    mib = 1024 ** 2
    raw = root / "4kn-reference.raw"
    with raw.open("xb") as stream:
        stream.truncate(128 * mib)
        for offset, length, value in [(0, 8192, 0x27), (4096 - 7, 19, 0x41),
                                      (32 * mib - 137, 8192, 0xa5),
                                      (128 * mib - 4096, 4096, 0x69)]:
            stream.seek(offset)
            stream.write(bytes([value]) * length)
    for mode in ("fixed", "dynamic"):
        image = fixtures / f"4kn-{mode}.vhdx"
        before = sha(image)
        run(native_reader, "--compare-4kn", image, raw)
        if sha(image) != before:
            raise AssertionError(f"Native read modified {mode} image")
        print(f"PASS native {mode} VHDX 4096-byte logical sectors, full byte comparison", flush=True)

    # Present the child with the supported suffix to test metadata rejection,
    # independently of the extension filter. Never resolve parents natively.
    child = fixtures / "child.avhdx"
    alias = root / "child.vhdx"
    shutil.copyfile(child, alias)
    original = sha(alias)
    result = subprocess.run([str(native_reader), str(alias), "0", "512", "0"],
                            capture_output=True, timeout=20)
    if result.returncode != 1 or b"parent" not in result.stderr or sha(alias) != original:
        raise AssertionError(f"Missing explicit native parent refusal: {result.stderr!r}")
    print("PASS native differencing VHDX refused without mutation", flush=True)


def timing(command, expected):
    samples = []
    for _ in range(3):
        start = time.perf_counter()
        actual = run(*command)
        samples.append(time.perf_counter() - start)
        if actual != expected:
            raise AssertionError("Extraction byte mismatch")
    return 1000 * statistics.median(samples)

def main(qemu, probe, fat, editor, fixtures, native_reader):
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
                decode(qemu, fmt, image, decoded)
                if decoded.stat().st_size != expected.stat().st_size or sha(decoded) != sha(expected):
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
            decode(qemu, fmt, image, decoded)
            print(run(*managed, "check", image, decoded).decode().strip())
            if run(fat, "cat", decoded, "1", "PROBE.BIN") != expected:
                raise AssertionError("QEMU-decoded native edit payload mismatch")
            print(f"PASS {extension} native write / DiscUtils read / QEMU decode; "
                  f"median wall time including process startup: native={native_ms:.1f} ms "
                  f"DiscUtils={managed_ms:.1f} ms", flush=True)

        verify_ntfs(qemu, fixtures, root)
        verify_advanced_vhdx(native_reader, fixtures, root)
        verify_avhdx_chain(qemu, managed, fixtures, root)
        verify_large_vhdx(qemu, managed, native_reader, root)

if __name__ == "__main__":
    if len(sys.argv) != 7:
        raise SystemExit("usage: test_discutils_interop.py QEMU PROBE_DLL FAT EDITOR FIXTURES VHDX_READER")
    main(*(pathlib.Path(a).resolve() for a in sys.argv[1:]))
