"""Disposable, NEVER-published live Update integration fixtures.

Only the first build replaces HTTP retrieval in a temporary CI checkout.
All package validation, WCX UI, worker launch, ACL checks and replacement
code are the actual production sources. The second build restores the
ordinary HTTPS implementation and changes only the version to 0.21.11.
The inactive architecture's members remain the pinned v0.21.5 fixture;
each Windows matrix lane builds and tests its own active architecture.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys
import zipfile

ROOT = Path(__file__).resolve().parents[1]
MARKER = b"ISO-WCX-TEST-ONLY-LOCAL-RELEASE-TRANSPORT"
OLD_SHA = "14048c39bd994e46d45222f75dbfb0f144f7ff0a1656a69d989f338fcd8c0c7e"
sys.path.insert(0, str(ROOT / "tests"))
from test_installer_zip import FAST_STABLE_FILES, FAST_PINS, check_pe, check_inf

LOCAL_GET = r'''
std::vector<std::uint8_t> http_get(const std::wstring& url,std::size_t maximum) {
    // Generated CI checkout only; no override exists in production source.
    wchar_t ci[16]{},root[32768]{};
    require(GetEnvironmentVariableW(L"GITHUB_ACTIONS",ci,16)==4 &&
            std::wstring_view(ci)==L"true","ISO-WCX-TEST-ONLY-LOCAL-RELEASE-TRANSPORT");
    const auto n=GetEnvironmentVariableW(L"ISO_WCX_QA_RELEASES",root,32768);
    require(n>0 && n<32768,"missing QA release fixture directory");
    auto dir=std::filesystem::path(root);
    require(dir.is_absolute() && dir==dir.lexically_normal(),"unsafe fixture directory");
    std::filesystem::path relative;
    if(url==github_api)relative=L"latest.json";
    else if(url==github_preview_api)relative=L"preview.json";
    else {
        const std::wstring base=L"https://github.com/sgennadi/ISO-WCX/releases/download/";
        for(const auto tag:{L"v0.21.10",L"v0.21.11"}) {
            for(const auto& name:{std::wstring(L"SHA256SUMS.txt"),
                                  L"ISO-WCX-"+std::wstring(tag)+L".zip"}) {
                if(url==base+tag+L"/"+name)relative=std::filesystem::path(tag)/name;
            }
        }
    }
    require(!relative.empty(),"unexpected QA release URL");
    std::ifstream in(dir/relative,std::ios::binary|std::ios::ate);
    require(bool(in),"cannot open local QA release fixture");
    const auto size=static_cast<std::streamoff>(in.tellg());
    require(size>0 && static_cast<std::uint64_t>(size)<=maximum,"fixture response size invalid");
    std::vector<std::uint8_t> data(static_cast<std::size_t>(size));
    in.seekg(0);
    require(bool(in.read(reinterpret_cast<char*>(data.data()),size)),"truncated fixture response");
    return data;
}
'''

def replace_once(data, old, new):
    assert data.count(old) == 1, old[:80]
    return data.replace(old, new)

def prepare(cache):
    src = ROOT / "src/wcx_updater.cpp"
    cm = ROOT / "CMakeLists.txt"
    cache.mkdir()
    original = src.read_bytes()
    (cache / "wcx_updater.original").write_bytes(original)
    (cache / "CMakeLists.original").write_bytes(cm.read_bytes())
    text = original.decode("utf-8")
    start = text.index("std::vector<std::uint8_t> http_get(")
    end = text.index("std::string as_text(", start)
    text = text[:start] + LOCAL_GET + text[end:]
    text = replace_once(text, "#include <iterator>", "#include <iterator>\n#include <fstream>")
    src.write_bytes(text.encode("utf-8"))
    print("TEST ONLY: generated local release retrieval in disposable checkout")

def next_build(cache):
    # No test transport in the new binary. Restore exact source bytes.
    (ROOT / "src/wcx_updater.cpp").write_bytes((cache / "wcx_updater.original").read_bytes())
    cm = (cache / "CMakeLists.original").read_bytes()
    (ROOT / "CMakeLists.txt").write_bytes(replace_once(
        cm, b"project(ISO_WCX VERSION 0.21.10 LANGUAGES C CXX)",
        b"project(ISO_WCX VERSION 0.21.11 LANGUAGES C CXX)"))

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def packages(cache, template, target, binary_name):
    assert digest(template) == OLD_SHA, "published v0.21.5 fixture changed"
    assert binary_name in {"ISO-WCX.wcx", "ISO-WCX.wcx64"}
    with zipfile.ZipFile(template) as z:
        assert set(z.namelist()) == FAST_STABLE_FILES and z.testzip() is None
        common = {n: z.read(n) for n in z.namelist()}
    for n, pin in FAST_PINS.items():
        assert hashlib.sha256(common[n]).hexdigest() == pin
    target.mkdir()
    (target / "latest.json").write_text(json.dumps({"tag_name": "v0.21.11"}), encoding="ascii")
    (target / "preview.json").write_text('{"workflow_runs":[]}', encoding="ascii")
    for version, source in (("0.21.10", "old.wcx"), ("0.21.11", "new.wcx")):
        files = dict(common)
        active = (cache / source).read_bytes()
        assert (MARKER in active) == (version == "0.21.10"), "wrong QA transport marker"
        assert ("ISO_WCX_QA_RELEASES".encode("utf-16le") in active) == (version == "0.21.10")
        check_pe(active, binary_name)
        assert b"IsoWcxOfflineUpdateWorkerW\0" in active
        files[binary_name] = active
        files["pluginst.inf"] = (ROOT / "pluginst.inf").read_bytes().replace(
            b"0.21.10", version.encode("ascii"))
        check_inf(files["pluginst.inf"], version, 0, 0)
        for name in ("README.md", "CHANGELOG.md", "RELEASE_NOTES.md", "PREVIEW.md"):
            if name in files:
                files[name] = b"DISPOSABLE QA FIXTURE - NEVER PUBLISH\n" + files[name]
        folder = target / ("v" + version)
        folder.mkdir()
        zipname = f"ISO-WCX-v{version}.zip"
        path = folder / zipname
        with zipfile.ZipFile(path, "x", compression=zipfile.ZIP_DEFLATED) as z:
            for name, data in sorted(files.items()):
                z.writestr(name, data)
        with zipfile.ZipFile(path) as z:
            assert z.testzip() is None and set(z.namelist()) == FAST_STABLE_FILES
            assert all(z.read(n) == b for n, b in files.items())
        (folder / "SHA256SUMS.txt").write_text(digest(path) + "  " + zipname + "\n", encoding="ascii")
        print("TEST ONLY:", version, binary_name, digest(path))
    # Return checkout to the original source/version; no test binary
    # or synthetic package is ever uploaded by the workflow.
    (ROOT / "CMakeLists.txt").write_bytes((cache / "CMakeLists.original").read_bytes())

if __name__ == "__main__":
    assert os.environ.get("GITHUB_ACTIONS") == "true", "disposable CI only"
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("action", choices=["prepare", "next", "packages"])
    ap.add_argument("cache", type=Path)
    ap.add_argument("--template", type=Path)
    ap.add_argument("--target", type=Path)
    ap.add_argument("--binary-name")
    args = ap.parse_args()
    if args.action == "prepare":
        prepare(args.cache)
    elif args.action == "next":
        next_build(args.cache)
    else:
        packages(args.cache, args.template, args.target, args.binary_name)
