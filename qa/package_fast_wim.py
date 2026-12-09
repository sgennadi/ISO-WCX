"""Build a disposable, combined Fast WIM QA ZIP. Not a release publisher.

Run with the two WCX binaries from the SAME experimental RC build and the
three original upstream wimlib archives. Do not install over a production
plugin; use a disposable Total Commander profile/VM.
"""
import argparse
import hashlib
import re
import struct
import tarfile
from pathlib import Path, PurePosixPath
import zipfile

PINNED = {
    "wimlib-1.14.5-windows-i686-bin.zip": "3739eb2291b9a86d2fcc2914c4b2b53317c045de214782e46588ed8350371905",
    "wimlib-1.14.5-windows-x86_64-bin.zip": "2f446d6fa3866582175f1a22a7be198eeee0aec7aba5b4e04ad25c99eae2d265",
    "wimlib-1.14.5.tar.gz": "84221a3abd5b91228f15f8e6065c335a336237b5738197b75bf419eea561a194",
}

def sha(data):
    return hashlib.sha256(data).hexdigest()

def require_pe(data, machine, label):
    if len(data) < 64 or data[:2] != b"MZ":
        raise ValueError(f"{label}: missing MZ")
    off = struct.unpack_from("<I", data, 60)[0]
    if off + 24 > len(data) or data[off:off+4] != b"PE\0\0":
        raise ValueError(f"{label}: invalid PE")
    actual = struct.unpack_from("<H", data, off+4)[0]
    flags = struct.unpack_from("<H", data, off+22)[0]
    if actual != machine or not flags & 0x2000:
        raise ValueError(f"{label}: incorrect machine or not a DLL")

def pinned(path):
    data = path.read_bytes()
    if path.name not in PINNED or sha(data) != PINNED[path.name]:
        raise ValueError(f"Unrecognized or modified upstream archive: {path}")
    return data

def upstream_runtime(path, arch, machine):
    pinned(path)
    out = {}
    with zipfile.ZipFile(path) as z:
        dlls = [n for n in z.namelist()
                if PurePosixPath(n).name.lower() == "libwim-15.dll"]
        if len(dlls) != 1:
            raise ValueError("Expected exactly one upstream libwim-15.dll")
        dll = z.read(dlls[0])
        require_pe(dll, machine, dlls[0])
        out[f"ISO-WCX-libwim-{arch}.dll"] = dll
        # Retain upstream notices and build instructions verbatim.
        for n in z.namelist():
            p = PurePosixPath(n)
            if p.is_absolute() or ".." in p.parts or "\\" in n:
                raise ValueError("Unsafe upstream archive member")
            if not n.endswith("/") and (p.suffix.lower() in {".txt", ".md"} or
                    p.name.upper().startswith(("COPYING", "LICENSE", "NOTICE", "README"))):
                out[f"wimlib-notices/{arch}/{n}"] = z.read(n)
    if len(out) == 1:
        raise ValueError("Missing upstream binary documentation")
    return out

def build(args):
    root = Path(__file__).resolve().parents[1]
    if not re.fullmatch(r"[1-9][0-9]{0,4}", args.build) or int(args.build) > 65535:
        raise ValueError("Invalid RC build number")
    files = {}
    for arch, machine, plugin, binary in (
        ("x86", 0x14c, args.x86, args.upstream / "wimlib-1.14.5-windows-i686-bin.zip"),
        ("x64", 0x8664, args.x64, args.upstream / "wimlib-1.14.5-windows-x86_64-bin.zip"),
    ):
        name = "ISO-WCX.wcx" if arch == "x86" else "ISO-WCX.wcx64"
        files[name] = plugin.read_bytes()
        require_pe(files[name], machine, name)
        files.update(upstream_runtime(binary, arch, machine))
    source = args.upstream / "wimlib-1.14.5.tar.gz"
    files["wimlib-source/" + source.name] = pinned(source)
    with tarfile.open(source, "r:gz") as t:
        notices = [m for m in t.getmembers() if m.isfile() and
                   PurePosixPath(m.name).name.upper().startswith(("COPYING", "LICENSE"))]
        if not notices:
            raise ValueError("Missing upstream source license")
        for m in notices:
            p = PurePosixPath(m.name)
            if p.is_absolute() or ".." in p.parts or "\\" in m.name:
                raise ValueError("Unsafe source archive member")
            files["wimlib-notices/source/" + m.name] = t.extractfile(m).read()
    for n in ("LICENSE", "THIRD_PARTY_NOTICES.txt"):
        files[n] = (root / n).read_bytes()
    inf = (root / "pluginst-preview.inf.in").read_text(encoding="utf-8")
    inf = inf.replace("@ISO_WCX_VERSION_DISPLAY@", f"v0.21.3 RC1 (Build {args.build}) FAST QA ONLY")
    inf = inf.replace("@ISO_WCX_VERSION_INI@", "0.21.3")
    inf = inf.replace("defaultdir=ISO-WCX\n", "defaultdir=ISO-WCX-Fast-QA\n")
    files["pluginst.inf"] = inf.encode("utf-8")
    files["FAST-QA-ONLY.txt"] = (
        "EXPERIMENTAL QA ONLY. Not approved for production or public release.\n"
        "Use a disposable VM and test copies of images. INF registration may change associations.\n"
        "The two WCX files must be supplied from the same RC build; the caller must verify version resources.\n"
        "Optional dynamic wimlib 1.14.5: LGPL-2.1-or-later. Original source archive and notices included.\n"
        "Source: https://wimlib.net/downloads/ ; runtime DLLs may be replaced by compatible builds.\n"
        "The standard THIRD_PARTY_NOTICES describes the native-only package; this QA ZIP adds wimlib.\n"
        "GUI, updater, distribution/license review and performance gates remain required.\n"
    ).encode("utf-8")
    files["SHA256SUMS.txt"] = "".join(
        f"{sha(data)}  {name}\n" for name, data in sorted(files.items())).encode("utf-8")
    if any(PurePosixPath(n).suffix.lower() in {".exe", ".cmd", ".bat", ".ps1"} for n in files):
        raise ValueError("Unexpected executable or script in package")
    # Exclusive creation: never overwrite an existing package.
    with zipfile.ZipFile(args.output, "x", compression=zipfile.ZIP_DEFLATED) as z:
        for name, data in sorted(files.items()):
            z.writestr(name, data)
    with zipfile.ZipFile(args.output) as z:
        if z.testzip() or set(z.namelist()) != set(files):
            raise ValueError("ZIP integrity or contents mismatch")
        for name, data in files.items():
            if sha(z.read(name)) != sha(data):
                raise ValueError(f"ZIP checksum mismatch: {name}")
    print(f"QA ZIP validated: {args.output}; SHA256={sha(args.output.read_bytes())}")

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--x86", type=Path, required=True)
    p.add_argument("--x64", type=Path, required=True)
    p.add_argument("--upstream", type=Path, required=True)
    p.add_argument("--build", required=True)
    p.add_argument("--output", type=Path, required=True)
    build(p.parse_args())
