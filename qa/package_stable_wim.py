"""Build the combined v0.21.10 Stable-channel candidate, never publish it."""
import argparse
import hashlib
from pathlib import Path, PurePosixPath
import tarfile
import zipfile

from package_fast_wim import pinned, upstream_runtime
from verify_fast_wim_package import RUNTIMES, pe

ROOT = Path(__file__).resolve().parents[1]
VERSION = "0.21.10"

def build(inputs, output):
    files = {}
    notices = [b"ISO-WCX optional wimlib 1.14.5 library (LGPL-2.1-or-later on Windows).\n"
               b"Original upstream notices below; source archive and rebuild instructions accompany this package.\n"
               b"https://wimlib.net/downloads/\n"]
    for arch, machine, wcx, suffix in (
            ("x86", 0x14c, "ISO-WCX.wcx", "i686"),
            ("x64", 0x8664, "ISO-WCX.wcx64", "x86_64")):
        files[wcx] = (inputs / wcx).read_bytes()
        pe(files[wcx], machine, wcx)
        # Never package a binary whose HTTP retrieval was substituted
        # for local fixture transport in the disposable GUI-test checkout.
        if (b"ISO-WCX-TEST-ONLY-LOCAL-RELEASE-TRANSPORT" in files[wcx] or
                "ISO_WCX_QA_RELEASES".encode("utf-16le") in files[wcx]):
            raise ValueError("Refusing disposable Update GUI fixture: " + wcx)
        upstream = upstream_runtime(inputs / f"wimlib-1.14.5-windows-{suffix}-bin.zip", arch, machine)
        name = f"ISO-WCX-libwim-{arch}.dll"
        data = upstream.pop(name)
        if data != (inputs / name).read_bytes() or hashlib.sha256(data).hexdigest() != RUNTIMES[name]:
            raise ValueError("Tested DLL differs from pinned upstream: " + name)
        files[name] = data
        if not any("LGPL" in n.upper() for n in upstream):
            raise ValueError("Missing binary LGPL notice")
        for n, data in sorted(upstream.items()):
            notices.extend([("\n===== " + n + " =====\n").encode(), data, b"\n"])
    source = inputs / "wimlib-1.14.5.tar.gz"
    files[source.name] = pinned(source)
    with tarfile.open(source, "r:gz") as t:
        licenses = sorted((m for m in t.getmembers() if m.isfile() and
                           PurePosixPath(m.name).name.upper().startswith(("COPYING", "LICENSE"))),
                          key=lambda m: m.name)
        if not any("LGPL" in m.name.upper() for m in licenses):
            raise ValueError("Missing source LGPL notice")
        for m in licenses:
            notices.extend([("\n===== " + m.name + " =====\n").encode(), t.extractfile(m).read(), b"\n"])
    files["WIMLIB-NOTICES.txt"] = b"".join(notices)
    files["WIMLIB-REBUILD.md"] = (ROOT / "docs/wimlib-local-rebuild.md").read_bytes()
    for name in ("pluginst.inf", "INSTALL_EN.txt", "INSTALL_RU.txt", "PREVIEW.md",
                 "LICENSE", "THIRD_PARTY_NOTICES.txt", "RELEASE_NOTES.md", "CHANGELOG.md"):
        files[name] = (ROOT / name).read_bytes()
    with zipfile.ZipFile(output, "x", compression=zipfile.ZIP_DEFLATED) as z:
        for name, data in sorted(files.items()):
            if not data or PurePosixPath(name).name != name:
                raise ValueError("Invalid flat package member")
            z.writestr(name, data)
    with zipfile.ZipFile(output) as z:
        if z.testzip() or set(z.namelist()) != set(files):
            raise ValueError("Package structure mismatch")
        for name, data in files.items():
            if z.read(name) != data:
                raise ValueError("Package content mismatch: " + name)
    print("Stable-channel candidate assembled; publication not authorized.")

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--inputs", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    a = p.parse_args()
    build(a.inputs, a.output)
