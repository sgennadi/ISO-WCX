"""Official Total Commander INF auto-install acceptance for the pinned B37 ZIP.

No manually written WCX registrations, production profiles or patched TC EXE.
Unknown prompts fail closed. Verify files, saved associations, restart, actual
ISO edits and independent DISM readback of both WIM indexes using Fast Engine.
"""
import configparser
import os
from pathlib import Path
import re
import shutil
import sys
import time
import zipfile

from real_tc_host import (Host, all_text, controls, digest, is_button, post,
                          text_of, wait_for, iso_case, wim_case)
from prepare_real_tc_b37 import EXPECTED

REQUIRED = ("ISO-WCX.wcx", "ISO-WCX.wcx64",
            "ISO-WCX-libwim-x86.dll", "ISO-WCX-libwim-x64.dll")


class InstallHost(Host):
    def wait_open(self):
        # This host starts on real directories with no WCX registered.
        pass


def read_ini(path):
    raw = path.read_bytes()
    # TC writes the Windows ANSI code page by default, including native
    # drive-label characters. BOM-marked Unicode INIs are supported as well.
    if raw.startswith((b"\xff\xfe", b"\xfe\xff")):
        encoding = "utf-16"
    elif raw.startswith(b"\xef\xbb\xbf"):
        encoding = "utf-8-sig"
    else:
        encoding = "mbcs"
    c = configparser.ConfigParser(interpolation=None, strict=False)
    c.read_string(raw.decode(encoding, errors="strict"))
    return c


def install(exe, base, package):
    assert digest(package) == EXPECTED
    assert exe.is_file() and exe.parent.is_relative_to(base.parent)
    base.mkdir()
    incoming = base / "incoming"
    incoming.mkdir()
    archive = incoming / package.name
    shutil.copyfile(package, archive)
    other = base / "other"
    other.mkdir()
    with zipfile.ZipFile(archive) as z:
        manifest = configparser.ConfigParser(interpolation=None)
        manifest.read_string(z.read("pluginst.inf").decode("utf-8"))
        info = manifest["plugininstall"]
        assert info["defaultdir"] == "ISO-WCX-Fast-QA"
        assert info["type"] == "wcx" and info["file"] == REQUIRED[0]
        extensions = set(info["defaultextension"].split(","))
        expected_files = {n: z.read(n) for n in REQUIRED}
    destination = exe.parent / "plugins" / "wcx" / info["defaultdir"]
    assert not destination.exists()
    h = InstallHost(exe, base / "host", None, incoming, other)
    initial = h.root / "wincmd.ini"
    try:
        h.startup()
        initial_config = read_ini(initial)
        if initial_config.has_section("PackerPlugins"):
            assert not dict(initial_config["PackerPlugins"]), "Unexpected existing WCX registrations"
        h.select_file(1, archive.name)
        post(h.query(1), 0x100, 0x0D)
        post(h.query(1), 0x101, 0x0D)
        accepted = False
        path_confirmed = False
        touched = set()
        started = time.monotonic()
        def approve(w, labels):
            candidates = [c for c in controls(w) if c.is_visible()
                          and c.is_enabled() and is_button(c)
                          and text_of(c).replace("&", "").strip().casefold() in labels]
            assert len(candidates) == 1, all_text(w)
            w.set_focus()
            post(candidates[0].handle, 0x00F5)
        def done():
            nonlocal accepted, path_confirmed
            windows = h.windows()
            live = {(w.handle, w.class_name(), all_text(w)) for w in windows}
            touched.intersection_update(live)
            for w in windows:
                if w.handle == h.main.handle or not w.is_enabled() or h.transient_hint(w):
                    continue
                details = all_text(w)
                key = (w.handle, w.class_name(), details)
                if key in touched:
                    continue
                lower = details.casefold()
                print("Installer dialog:", w.class_name(), repr(details), flush=True)
                screenshot = w.capture_as_image()
                if screenshot is not None:
                    screenshot.save(h.root / f"install-{time.monotonic_ns()}.png")
                if (not accepted and "iso-wcx" in lower and "plugin" in lower
                        and "install" in lower and ("this archive" in lower or "do you want" in lower)):
                    approve(w, {"yes", "ok", "install"})
                    accepted = True
                elif (accepted and not path_confirmed
                      and w.class_name().upper() == "TCHECKEDITBOX"):
                    # TC 11.58 uses the plugin description as the dialog
                    # title, not "Install directory". Confirm the actual
                    # default path only; do not change overwrite settings.
                    if "iso-wcx" not in lower or "confirm overwrites" not in lower:
                        raise RuntimeError("Unrecognized install path dialog: " + details)
                    edits = [c for c in controls(w) if c.is_visible() and c.is_enabled()
                             and "edit" in c.class_name().casefold()
                             and c.handle != w.handle]
                    matching = [c for c in edits if text_of(c)
                                and Path(text_of(c)).resolve() == destination.resolve()]
                    if len(matching) != 1 or destination.exists():
                        raise RuntimeError("Unexpected or nonempty installation destination: " + details)
                    approve(w, {"ok"})
                    path_confirmed = True
                elif accepted and ("extension" in lower or "associate" in lower or "packer plugin" in lower):
                    # Each prompt must name an expected archive extension. No generic Yes.
                    words = set(re.findall(r"[a-z0-9]+", lower))
                    if not extensions.intersection(words):
                        raise RuntimeError("Unrecognized association prompt: " + details)
                    approve(w, {"yes", "ok", "associate"})
                elif accepted and ("successfully installed" in lower or "installation complete" in lower):
                    approve(w, {"ok"})
                elif w.class_name().upper() == "TDLG2FILEACTIONMIN":
                    continue
                else:
                    raise RuntimeError("Unexpected installer dialog: " + details)
                touched.add(key)
            return (accepted and path_confirmed and h.main.is_enabled() and
                    all((destination / name).is_file() for name in REQUIRED))
        wait_for("native TC plugin installation and extracted runtime", done, 120)
        assert accepted and time.monotonic() >= started
        h.save_evidence()
    except Exception:
        h.save_evidence()
        raise
    finally:
        h.stop()
    for name, data in expected_files.items():
        assert (destination / name).read_bytes() == data, name
    config = read_ini(initial)
    associations = config["PackerPlugins"]
    for extension in ("iso", "udf", "wim", "esd", "swm"):
        value = associations[extension]
        print("Saved native association:", extension, repr(value), flush=True)
        # TC can initially store the plugin path without a cached capability
        # prefix. Do not invent flags or write back a repaired INI. Require
        # the exact installed WCX path, then prove F5/F7/Delete on restart.
        match = re.fullmatch(r"([0-9]+),(.*)", value)
        flags = int(match.group(1)) if match else None
        path = match.group(2) if match else value
        path = re.sub(r"%COMMANDER_PATH%", lambda _: str(exe.parent), path, flags=re.I)
        target = Path(os.path.expandvars(path.strip().strip('"')))
        if not target.is_absolute():
            target = exe.parent / target
        assert target.resolve() in {(destination / n).resolve() for n in REQUIRED[:2]}, (extension, value)
        if flags is not None and extension in ("iso", "udf", "wim"):
            assert flags & 11 == 11, (extension, value)
        if flags is None:
            print("No cached capability mask; actual restarted host dispatch is mandatory", flush=True)
    print("PASS: native INF installation; both WCX/runtime architectures exact; saved ISO/UDF/WIM/ESD/SWM associations", flush=True)
    # Each restarted host gets a fresh diagnostic directory, and a copy of
    # TC's own saved INI. Never insert a packer registration ourselves.
    iso_case(exe, base / "installed-iso", None, existing_ini=initial)
    wim_case(exe, base / "installed-wim", None, existing_ini=initial, require_direct=True)
    print("PASS: restarted native TC installation; ISO and WIM F5, F7, Delete and verified direct libwim route", flush=True)


if __name__ == "__main__":
    if len(sys.argv) != 4:
        raise SystemExit("expected TC exe, private workspace, pinned B37 ZIP")
    install(*(Path(x).resolve() for x in sys.argv[1:]))
