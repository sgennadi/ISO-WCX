"""Exercise the native decoder with independent Python ZIP fixtures."""
import pathlib
import stat
import struct
import subprocess
import sys
import tempfile
import warnings
import zipfile
from test_installer_zip import FAST_STABLE_FILES, MACHINES, FAST_MACHINES, fake_pe

VERSION = "v0.21.5"
INF = (b"[plugininstall]\r\nversion=0.21.5\r\ntype=wcx\r\n"
       b"file=ISO-WCX.wcx\r\ndefaultdir=ISO-WCX\r\n"
       b"description=ISO-WCX v0.21.5 Stable\r\ndefaultextension=iso,wim\r\n")
FILES = {name: fake_pe(*(MACHINES | FAST_MACHINES)[name])
         if name in (MACHINES | FAST_MACHINES)
         else INF if name == "pluginst.inf" else b"fixture"
         for name in sorted(FAST_STABLE_FILES)}


def main():
    executable = sys.argv[1]
    with tempfile.TemporaryDirectory() as temp:
        path = pathlib.Path(temp) / "package.zip"

        def check(data, expected, tag=VERSION):
            path.write_bytes(data)
            p = subprocess.run([executable, str(path), tag], capture_output=True, text=True)
            # A crash/ASan abort is not a valid rejection.
            if p.returncode != (0 if expected else 1):
                raise AssertionError(f"unexpected preflight result: {p.returncode} {p.stdout} {p.stderr}")

        def make(items, compression=zipfile.ZIP_DEFLATED):
            with warnings.catch_warnings():
                warnings.simplefilter("ignore", UserWarning)
                with zipfile.ZipFile(path, "w", compression=compression) as z:
                    for name, data in items:
                        z.writestr(name, data)
            return path.read_bytes()

        good = make(FILES.items())
        check(good, True)
        check(make(FILES.items(), zipfile.ZIP_STORED), True)
        check(good, False, "v0.21.6")
        for name in ("../ISO-WCX.wcx", "iso-wcx.wcx", "ISO-WCX.wcx:evil",
                     "folder/ISO-WCX.wcx", "setup.exe"):
            mutated = dict(FILES)
            mutated[name] = mutated.pop("ISO-WCX.wcx")
            check(make(mutated.items()), False)
        entries = list(FILES.items())
        check(make(entries[:-1]+[entries[0]]), False)
        check(make(entries[:-1]), False)
        swapped = dict(FILES)
        swapped["ISO-WCX.wcx"] = FILES["ISO-WCX.wcx64"]
        check(make(swapped.items()), False)
        for invalid_inf in (
            INF+b"version=0.21.5\r\n",
            INF+b"description=ISO-WCX v0.21.5 Stable\r\n",
            INF.replace(b"Stable", b"RC1"),
            INF.replace(b"iso,wim", b"iso,iso,wim"),
            INF.replace(b"iso,wim", b"iso,wim,"),
            INF.replace(b"iso,wim", b"iso"),
            INF.replace(b"iso,wim", b"iso,wim/evil"),
            INF.replace(b"description=", b"unknown="),
        ):
            bad_inf = dict(FILES)
            bad_inf["pluginst.inf"] = invalid_inf
            check(make(bad_inf.items()), False)
        symlink = zipfile.ZipInfo("LICENSE")
        symlink.create_system = 3
        symlink.external_attr = (stat.S_IFLNK | 0o777) << 16
        check(make([(symlink if n=="LICENSE" else n, b) for n,b in entries]), False)
        check(good[:-1], False)
        check(good+b"hidden", False)
        cd = struct.unpack_from("<I", good, len(good)-6)[0]
        for field, fmt, value in (
            (8, "<H", 1),             # encrypted
            (10, "<H", 99),           # unsupported method
            (24, "<I", 0xffffffff),   # size overflow / ZIP64
            (34, "<H", 1),            # split disk
            (42, "<I", cd),           # local header inside central directory
        ):
            modified = bytearray(good)
            struct.pack_into(fmt, modified, cd+field, value)
            check(modified, False)
        local = bytearray(good)
        local[30] ^= 1
        check(local, False)
        corrupt = bytearray(make(FILES.items(), zipfile.ZIP_STORED))
        first_data = 30 + struct.unpack_from("<H", corrupt, 26)[0]
        corrupt[first_data] ^= 1
        check(corrupt, False)
        print("PASS: valid ZIP, malformed headers, CRC, wrong PE, duplicate, traversal, symlink and INF rejection")


if __name__ == "__main__":
    main()
