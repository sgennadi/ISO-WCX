"""Independent post-build verifier for the Fast WIM QA ZIP.

This is deliberately NOT a Stable publisher. Compare the real package with
the exact tested WCX inputs and pinned upstream archives, not just with a
self-generated checksum manifest. Do not extract any archive under test.
"""
import argparse
import hashlib
import io
from pathlib import Path, PurePosixPath
import re
import stat
import struct
import tarfile
import tempfile
import warnings
import zipfile

PINS = {
    "wimlib-1.14.5-windows-i686-bin.zip": "3739eb2291b9a86d2fcc2914c4b2b53317c045de214782e46588ed8350371905",
    "wimlib-1.14.5-windows-x86_64-bin.zip": "2f446d6fa3866582175f1a22a7be198eeee0aec7aba5b4e04ad25c99eae2d265",
    "wimlib-1.14.5.tar.gz": "84221a3abd5b91228f15f8e6065c335a336237b5738197b75bf419eea561a194",
}
RUNTIMES = {
    "ISO-WCX-libwim-x86.dll": "a79b428fea9d1bded38a45eab854bd72f0a31fd878c0d3132cfdfd4899498053",
    "ISO-WCX-libwim-x64.dll": "ba853ee1e3fc5f5798581f02e8e066ba07a0a2375f0bf444fe981431fd508495",
}
LIMIT = 64 * 1024 * 1024

def require(ok, message):
    if not ok:
        raise ValueError(message)

def sha(data):
    return hashlib.sha256(data).hexdigest()

def safe_name(name):
    p = PurePosixPath(name)
    require(not p.is_absolute() and name == p.as_posix() and
            all(part not in {".", ".."} and not part.endswith((".", " "))
                for part in p.parts) and
            not re.search(r'[\x00-\x1f\x7f\\:<>|"*?]', name),
            "unsafe archive name: " + repr(name))

def pe(data, machine, label):
    require(len(data) >= 64 and data[:2] == b"MZ", label + ": invalid DOS header")
    off = struct.unpack_from("<I", data, 60)[0]
    require(64 <= off <= len(data) - 26 and data[off:off+4] == b"PE\0\0",
            label + ": invalid PE header")
    actual, _, _, _, _, optional_size, flags = struct.unpack_from("<HHIIIHH", data, off+4)
    require(optional_size >= 2 and off + 24 + optional_size <= len(data),
            label + ": truncated optional header")
    magic = struct.unpack_from("<H", data, off+24)[0]
    require(actual == machine and magic == (0x10b if machine == 0x14c else 0x20b)
            and flags & 0x2000, label + ": architecture or DLL mismatch")

def add(expected, name, data):
    safe_name(name)
    require(name.casefold() not in {n.casefold() for n in expected},
            "ambiguous expected member: " + name)
    require(0 < len(data) <= LIMIT, "empty/oversized input: " + name)
    expected[name] = data

def expected_members(inputs, source, build):
    require(all(re.fullmatch(r"[0-9a-f]{64}", h) for h in (*PINS.values(), *RUNTIMES.values())),
            "invalid configured SHA256 pin")
    require(1 <= build <= 65535, "invalid build number")
    expected = {}
    for arch, machine, plugin, upstream in (
        ("x86", 0x14c, "ISO-WCX.wcx", "i686"),
        ("x64", 0x8664, "ISO-WCX.wcx64", "x86_64"),
    ):
        data = (inputs / plugin).read_bytes()
        pe(data, machine, plugin)
        add(expected, plugin, data)
        filename = f"wimlib-1.14.5-windows-{upstream}-bin.zip"
        data = (inputs / filename).read_bytes()
        require(sha(data) == PINS[filename], "upstream binary archive pin mismatch: " + filename + "; actual=" + sha(data))
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            names = z.namelist()
            dlls = [n for n in names if PurePosixPath(n).name.lower() == "libwim-15.dll"]
            require(len(dlls) == 1, "upstream DLL ambiguity")
            runtime = f"ISO-WCX-libwim-{arch}.dll"
            dll = z.read(dlls[0])
            require(sha(dll) == RUNTIMES[runtime], "upstream runtime pin mismatch")
            pe(dll, machine, runtime)
            add(expected, runtime, dll)
            notices = []
            for entry in z.infolist():
                if entry.is_dir():
                    continue
                n = entry.filename
                safe_name(n)
                p = PurePosixPath(n)
                if (p.suffix.lower() in {".txt", ".md"} or
                        p.name.upper().startswith(("COPYING", "LICENSE", "NOTICE", "README"))):
                    add(expected, f"wimlib-notices/{arch}/{n}", z.read(entry))
                    notices.append(p.name.upper())
            require(any("LGPL" in n for n in notices), "upstream LGPL notice missing")
            require(any("GPLV3" in n for n in notices), "upstream GPLv3 notice missing")
            require(any(n.startswith("README.WINDOWS") for n in notices),
                    "upstream Windows build instructions missing")
    name = "wimlib-1.14.5.tar.gz"
    data = (inputs / name).read_bytes()
    require(sha(data) == PINS[name], "upstream source archive pin mismatch")
    add(expected, "wimlib-source/" + name, data)
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as t:
        notices = []
        for entry in t:
            if not entry.isfile():
                continue
            if PurePosixPath(entry.name).name.upper().startswith(("COPYING", "LICENSE")):
                f = t.extractfile(entry)
                require(f is not None and 0 < entry.size <= LIMIT, "invalid source license")
                add(expected, "wimlib-notices/source/" + entry.name, f.read())
                notices.append(PurePosixPath(entry.name).name.upper())
        require(any("LGPL" in n for n in notices), "source LGPL text missing")
    for name in ("LICENSE", "THIRD_PARTY_NOTICES.txt"):
        add(expected, name, (source / name).read_bytes())
    template = (source / "pluginst-preview.inf.in").read_text(encoding="utf-8")
    inf = template.replace("@ISO_WCX_VERSION_DISPLAY@", f"v0.21.3 RC1 (Build {build}) FAST QA ONLY")
    inf = inf.replace("@ISO_WCX_VERSION_INI@", "0.21.3")
    inf = inf.replace("defaultdir=ISO-WCX\n", "defaultdir=ISO-WCX-Fast-QA\n")
    require("@" not in inf and "defaultdir=ISO-WCX-Fast-QA\n" in inf, "unexpected INF template")
    add(expected, "pluginst.inf", inf.encode())
    return expected

def verify(package, expected):
    with zipfile.ZipFile(package) as z:
        entries = z.infolist()
        names = [e.filename for e in entries]
        require(len(names) == len(set(n.casefold() for n in names)),
                "duplicate or case-ambiguous member")
        for e in entries:
            safe_name(e.filename)
            require(not e.is_dir() and 0 < e.file_size <= LIMIT and
                    not (e.create_system == 3 and stat.S_ISLNK(e.external_attr >> 16)),
                    "unsafe/empty/oversized member")
        require(sum(e.file_size for e in entries) <= 128*1024*1024, "package too large")
        require(set(names) == set(expected) | {"FAST-QA-ONLY.txt", "SHA256SUMS.txt"},
                "unexpected/missing package members")
        require(z.testzip() is None, "ZIP CRC mismatch")
        for name, data in expected.items():
            require(z.read(name) == data, "independent input mismatch: " + name)
        disclaimer = z.read("FAST-QA-ONLY.txt").decode("utf-8")
        require("EXPERIMENTAL QA ONLY" in disclaimer and
                "Not approved for production or public release" in disclaimer,
                "QA warning missing")
        manifest = {}
        for line in z.read("SHA256SUMS.txt").decode("utf-8").splitlines():
            match = re.fullmatch(r"([0-9a-f]{64})  (.+)", line)
            require(match is not None, "malformed manifest")
            digest, name = match.groups()
            require(name not in manifest, "duplicate manifest member")
            manifest[name] = digest
        require(set(manifest) == set(names)-{"SHA256SUMS.txt"}, "manifest membership mismatch")
        for name, digest in manifest.items():
            require(sha(z.read(name)) == digest, "manifest hash mismatch: " + name)
    return sha(package.read_bytes())

def mutation_tests(package, expected):
    with zipfile.ZipFile(package) as z:
        files = {n:z.read(n) for n in z.namelist() if n != "SHA256SUMS.txt"}
    with tempfile.TemporaryDirectory(prefix="wcx-fast-package-") as folder:
        root = Path(folder)
        def reject(label, mutate, extra=None, symlink=None, bad_manifest=False):
            copy = dict(files)
            mutate(copy)
            manifest = "".join(f"{sha(data)}  {n}\n" for n,data in sorted(copy.items()))
            if bad_manifest:
                manifest = manifest + manifest.splitlines()[0] + "\n"
            p = root / (label+".zip")
            with warnings.catch_warnings():
                warnings.simplefilter("ignore", UserWarning)
                with zipfile.ZipFile(p, "w", compression=zipfile.ZIP_STORED) as z:
                    for n,data in copy.items():
                        if n == symlink:
                            info = zipfile.ZipInfo(n)
                            info.create_system = 3
                            info.external_attr = (stat.S_IFLNK | 0o777) << 16
                            z.writestr(info, data)
                        else:
                            z.writestr(n,data)
                    z.writestr("SHA256SUMS.txt",manifest.encode())
                    if extra:
                        z.writestr(extra,copy[extra])
            try:
                verify(p,expected)
            except ValueError as e:
                print("PASS reject",label,str(e))
            else:
                raise AssertionError("accepted mutated ZIP: "+label)
            p.unlink()
        x,y = "ISO-WCX-libwim-x86.dll","ISO-WCX-libwim-x64.dll"
        def swap(d):
            d[x],d[y] = d[y],d[x]
        reject("swapped-runtimes",swap)
        reject("tampered-runtime",lambda d:d.update({x:d[x]+b"x"}))
        reject("missing-source",lambda d:d.pop("wimlib-source/wimlib-1.14.5.tar.gz"))
        notice = next(n for n in files if n.startswith("wimlib-notices/x64/") and "LGPL" in n.upper())
        reject("missing-license",lambda d:d.pop(notice))
        reject("altered-license",lambda d:d.update({notice:b"license removed"}))
        reject("mixed-WCX-build",lambda d:d.update({"ISO-WCX.wcx":d["ISO-WCX.wcx"]+b"x"}))
        reject("foreign-DLL",lambda d:d.update({"other.dll":b"extra"}))
        reject("case-collision",lambda d:d.update({"iso-wcx.wcx":b"extra"}))
        reject("path-traversal",lambda d:d.update({"../evil.dll":b"extra"}))
        reject("duplicate-member",lambda d:None,extra=x)
        reject("symlink",lambda d:None,symlink="LICENSE")
        reject("duplicate-manifest",lambda d:None,bad_manifest=True)
        reject("wrong-INF",lambda d:d.update({"pluginst.inf":d["pluginst.inf"].replace(b"Fast-QA",b"Stable")}))
    print("PASS 13 negative ZIP cases with independently regenerated manifests")

if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--package",type=Path,required=True)
    p.add_argument("--inputs",type=Path,required=True)
    p.add_argument("--source",type=Path,required=True)
    p.add_argument("--build",type=int,required=True)
    p.add_argument("--mutations",action="store_true")
    args=p.parse_args()
    expected=expected_members(args.inputs,args.source,args.build)
    print("PASS exact Fast QA ZIP SHA256",verify(args.package,expected))
    if args.mutations:
        mutation_tests(args.package,expected)
