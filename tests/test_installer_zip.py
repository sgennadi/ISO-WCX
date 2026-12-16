#!/usr/bin/env python3
"""Validate the complete Total Commander ZIP, including both native PE bitnesses.

CI-only test. This verifier and Python are NOT packaged as plugin dependencies.
"""
from __future__ import annotations

import configparser
import hashlib
import io
import pathlib
import stat
import struct
import sys
import tempfile
import zipfile

COMMON_FILES = frozenset({
    "ISO-WCX.wcx",
    "ISO-WCX.wcx64",
    "pluginst.inf",
    "PREVIEW.md",
    "INSTALL_RU.txt",
    "INSTALL_EN.txt",
    "THIRD_PARTY_NOTICES.txt",
    "LICENSE",
})
PREVIEW_FILES = COMMON_FILES | {"ISO-WCX-F5-Repair.ps1"}
STABLE_FILES = COMMON_FILES | {"RELEASE_NOTES.md", "CHANGELOG.md"}
FILES = PREVIEW_FILES  # Retain the original Preview fixture alias.
MACHINES = {"ISO-WCX.wcx": (0x014C, 0x010B),
            "ISO-WCX.wcx64": (0x8664, 0x020B)}
FAST_MACHINES = {"ISO-WCX-libwim-x86.dll": (0x014C, 0x010B),
                 "ISO-WCX-libwim-x64.dll": (0x8664, 0x020B)}
FAST_PINS = {
    "ISO-WCX-libwim-x86.dll": "a79b428fea9d1bded38a45eab854bd72f0a31fd878c0d3132cfdfd4899498053",
    "ISO-WCX-libwim-x64.dll": "ba853ee1e3fc5f5798581f02e8e066ba07a0a2375f0bf444fe981431fd508495",
    "wimlib-1.14.5.tar.gz": "84221a3abd5b91228f15f8e6065c335a336237b5738197b75bf419eea561a194",
}
FAST_STABLE_FILES = STABLE_FILES | set(FAST_PINS) | {"WIMLIB-NOTICES.txt", "WIMLIB-REBUILD.md"}
# Explicit release profile: an absent wimlib runtime must never silently
# downgrade a Fast WIM release to the legacy package schema.
FAST_STABLE_VERSIONS = frozenset({"0.21.3", "0.21.4", "0.21.5", "0.21.6", "0.21.7", "0.21.8", "0.21.9", "0.21.10"})
REQUIRED_EXTENSIONS = frozenset({"iso", "udf", "wim", "esd", "swm",
                                 "flp", "bif", "imz"})
PREVIEW_EXTENSIONS = frozenset({"fdi", "hdi", "nhd"})


def check_pe(blob: bytes, name: str) -> None:
    """Read PE COFF headers directly, without helper executables or imports."""
    assert len(blob) >= 128 and blob[:2] == b"MZ", f"{name}: no DOS MZ header"
    offset = struct.unpack_from("<I", blob, 0x3C)[0]
    assert 64 <= offset <= len(blob) - 26, f"{name}: invalid PE header offset"
    assert blob[offset:offset + 4] == b"PE\x00\x00", f"{name}: invalid PE signature"
    machine = struct.unpack_from("<H", blob, offset + 4)[0]
    size_optional = struct.unpack_from("<H", blob, offset + 20)[0]
    characteristics = struct.unpack_from("<H", blob, offset + 22)[0]
    assert size_optional >= 2 and offset + 24 + size_optional <= len(blob), (
        f"{name}: incomplete optional header")
    magic = struct.unpack_from("<H", blob, offset + 24)[0]
    expected_machine, expected_magic = (MACHINES | FAST_MACHINES)[name]
    assert machine == expected_machine and magic == expected_magic, (
        f"{name}: wrong architecture machine=0x{machine:04X} "
        f"optional=0x{magic:04X}")
    assert characteristics & 0x2000, f"{name}: PE is not marked as a DLL"


def check_inf(payload: bytes, version: str, rc: int, build: int) -> None:
    config = configparser.ConfigParser(interpolation=None, strict=True)
    config.read_string(payload.decode("utf-8-sig"))
    assert config.has_section("plugininstall"), "Missing [plugininstall] section"
    settings = config["plugininstall"]
    assert settings.get("version") == version, "Installer version mismatch"
    label = f"v{version} RC{rc} (Build {build})" if rc else f"v{version} Stable"
    assert label in settings.get("description", ""), "Incorrect RC/build or Stable label in INF"
    assert settings.get("type", "").lower() == "wcx", "Incorrect plugin type"
    assert settings.get("file") == "ISO-WCX.wcx", "Wrong primary plugin filename"
    assert settings.get("defaultdir") == "ISO-WCX", "Wrong install directory"
    extensions = [x.strip().lower()
                  for x in settings.get("defaultextension", "").split(",")]
    assert all(extensions) and len(set(extensions)) == len(extensions), (
        "Missing/duplicate default extensions")
    expected = REQUIRED_EXTENSIONS | (PREVIEW_EXTENSIONS if rc else frozenset())
    assert expected.issubset(extensions), "Required ISO/WIM and legacy associations are missing"
    if not rc:
        assert not PREVIEW_EXTENSIONS.intersection(extensions), "Preview-only associations in Stable INF"


def verify(path: pathlib.Path, version: str, rc: int, build: int) -> str:
    assert rc >= 0 and build >= 0 and (rc > 0 or build == 0), "Invalid channel/build identity"
    fast = not rc and version in FAST_STABLE_VERSIONS
    expected_files = PREVIEW_FILES if rc else FAST_STABLE_FILES if fast else STABLE_FILES
    # Validate the actual distributable ZIP, not only uncompressed CI outputs.
    with zipfile.ZipFile(path) as package:
        entries = package.infolist()
        names = [entry.filename for entry in entries]
        assert len(entries) == len(expected_files) and set(names) == expected_files, (
            f"Unexpected installer files: {names}")
        assert len({name.casefold() for name in names}) == len(names), (
            "Duplicate or ambiguous ZIP entries")
        assert all(
            entry.filename == pathlib.PurePosixPath(entry.filename).name
            and entry.file_size > 0 and entry.file_size < 100 * 1024 * 1024
            and not (entry.create_system == 3 and
                     stat.S_ISLNK(entry.external_attr >> 16))
            for entry in entries
        ), "Unsafe, empty or oversized ZIP entry"
        assert package.testzip() is None, "ZIP CRC integrity verification failed"
        for name in MACHINES:
            check_pe(package.read(name), name)
        if fast:
            for name in FAST_MACHINES:
                check_pe(package.read(name), name)
            for name, expected in FAST_PINS.items():
                assert hashlib.sha256(package.read(name)).hexdigest() == expected, (
                    f"Untrusted Fast WIM dependency: {name}")
            notices = package.read("WIMLIB-NOTICES.txt")
            assert b"LGPL" in notices and b"COPYING" in notices, "Missing wimlib notices"
        check_inf(package.read("pluginst.inf"), version, rc, build)
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    return digest


def fake_pe(machine: int, magic: int) -> bytes:
    header = bytearray(512)
    header[:2] = b"MZ"
    struct.pack_into("<I", header, 0x3C, 0x80)
    header[0x80:0x84] = b"PE\x00\x00"
    struct.pack_into("<H", header, 0x84, machine)
    struct.pack_into("<H", header, 0x80 + 20, 0xE0 if magic == 0x010B else 0xF0)
    struct.pack_into("<H", header, 0x80 + 22, 0x2102)
    struct.pack_into("<H", header, 0x80 + 24, magic)
    return bytes(header)


def selftest() -> None:
    version, rc, build = "0.21.2", 1, 123
    inf = (
        "[plugininstall]\n"
        f"description=ISO-WCX v{version} RC{rc} (Build {build})\n"
        f"version={version}\ntype=wcx\nfile=ISO-WCX.wcx\n"
        "defaultdir=ISO-WCX\n"
        "defaultextension=iso,udf,wim,esd,swm,flp,bif,imz,fdi,hdi,nhd\n"
    ).encode()
    with tempfile.TemporaryDirectory(prefix="iso-wcx-package-check-") as folder:
        good = pathlib.Path(folder) / "valid.zip"
        with zipfile.ZipFile(good, "w") as z:
            for name in sorted(FILES):
                payload = (fake_pe(*MACHINES[name]) if name in MACHINES
                           else inf if name == "pluginst.inf" else b"fixture")
                z.writestr(name, payload, compress_type=zipfile.ZIP_DEFLATED)
        assert len(verify(good, version, rc, build)) == 64
        bad = pathlib.Path(folder) / "bad-arch.zip"
        with zipfile.ZipFile(bad, "w") as z:
            for name in sorted(FILES):
                payload = (fake_pe(*MACHINES["ISO-WCX.wcx64"])
                           if name == "ISO-WCX.wcx"
                           else fake_pe(*MACHINES[name]) if name in MACHINES
                           else inf if name == "pluginst.inf" else b"fixture")
                z.writestr(name, payload)
        try:
            verify(bad, version, rc, build)
        except AssertionError as error:
            assert "wrong architecture" in str(error)
        else:
            raise AssertionError("Verifier accepted swapped WCX architecture")
        try:
            verify(good, version, rc + 1, build)
        except AssertionError as error:
            assert "RC/build" in str(error)
        else:
            raise AssertionError("Verifier accepted incorrect RC metadata")
        stable_inf = inf.replace(f"RC{rc} (Build {build})".encode(), b"Stable").replace(b",fdi,hdi,nhd", b"")
        stable = pathlib.Path(folder) / "stable.zip"

        def write_stable(entries=STABLE_FILES, settings=stable_inf, *, swap=False,
                         symlink=False):
            with zipfile.ZipFile(stable, "w") as z:
                for name in sorted(entries):
                    if symlink and name == "LICENSE":
                        entry = zipfile.ZipInfo(name)
                        entry.create_system = 3
                        entry.external_attr = (stat.S_IFLNK | 0o777) << 16
                        z.writestr(entry, "somewhere")
                    else:
                        machine = ("ISO-WCX.wcx64" if swap and name == "ISO-WCX.wcx"
                                   else name)
                        payload = (fake_pe(*MACHINES[machine]) if name in MACHINES
                                   else settings if name == "pluginst.inf" else b"fixture")
                        z.writestr(name, payload)

        def refuse(expected, version_arg=version, rc_arg=0, build_arg=0):
            try:
                verify(stable, version_arg, rc_arg, build_arg)
            except AssertionError as error:
                assert expected in str(error), str(error)
            else:
                raise AssertionError(f"Verifier accepted invalid Stable ZIP: {expected}")

        write_stable()
        assert len(verify(stable, version, 0, 0)) == 64
        refuse("version mismatch", version_arg="0.21.1")
        for fast_version in sorted(FAST_STABLE_VERSIONS):
            refuse("Unexpected installer files", version_arg=fast_version)
            settings = stable_inf.replace(version.encode(), fast_version.encode())
            # Correctly named, correctly shaped fake PE files are still not
            # the pinned upstream bytes. Exercise the fast profile itself.
            with zipfile.ZipFile(stable, "w") as z:
                for name in sorted(FAST_STABLE_FILES):
                    machines = MACHINES | FAST_MACHINES
                    payload = (fake_pe(*machines[name]) if name in machines
                               else settings if name == "pluginst.inf"
                               else b"LGPL COPYING synthetic fixture")
                    z.writestr(name, payload)
            refuse("Untrusted Fast WIM dependency", version_arg=fast_version)
            write_stable(FAST_STABLE_FILES - {"ISO-WCX-libwim-x64.dll"},
                         settings=settings)
            refuse("Unexpected installer files", version_arg=fast_version)
            write_stable()
        refuse("Invalid channel/build", build_arg=123)
        refuse("Unexpected installer files", rc_arg=1, build_arg=123)
        write_stable(STABLE_FILES - {"LICENSE"})
        refuse("Unexpected installer files")
        write_stable(STABLE_FILES | {"setup.exe"})
        refuse("Unexpected installer files")
        write_stable(STABLE_FILES | {"untrusted.dll"})
        refuse("Unexpected installer files")
        write_stable(STABLE_FILES | {"ISO-WCX-F5-Repair.ps1"})
        refuse("Unexpected installer files")
        write_stable(settings=inf)
        refuse("Stable label")
        write_stable(settings=stable_inf.replace(b"flp,bif,imz", b"flp,bif,imz,fdi"))
        refuse("Preview-only associations")
        write_stable(settings=stable_inf.replace(b",imz", b""))
        refuse("Required ISO/WIM")
        write_stable(swap=True)
        refuse("wrong architecture")
        write_stable(symlink=True)
        refuse("Unsafe, empty or oversized")
        print("PASS: Stable ZIP positive and negative cases, including both Fast WIM release profiles")
    print("PASS: Preview and Stable installer ZIP verifier self-tests")


if __name__ == "__main__":
    if sys.argv[1:] == ["--selftest"]:
        selftest()
    elif len(sys.argv) == 5:
        filename = pathlib.Path(sys.argv[1])
        digest = verify(filename, sys.argv[2], int(sys.argv[3]), int(sys.argv[4]))
        print(f"PASS: one x86+x64 WCX installer, correct INF and ZIP CRC, SHA256={digest}")
    else:
        sys.exit("Usage: test_installer_zip.py --selftest | <zip> <version> <rc> <build>")
