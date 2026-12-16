"""Acceptance of the real Total Commander INF installer, never preregister WCX.

Run only on the isolated, disposable Windows runner with the verified ZIP.
The pinned candidate harness is imported via its explicit directory.
"""
import configparser
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import zipfile

exe, root, archive, candidate_qa = (Path(p).resolve() for p in sys.argv[1:5])
sys.path.insert(0, str(candidate_qa))
import real_tc_host as h
import win32gui
import pywintypes

ROOT = root
ROOT.mkdir()
candidate_version = os.environ.get("TC_QA_VERSION", "")
assert candidate_version in ("0.21.3", "0.21.4", "0.21.5", "0.21.6", "0.21.7", "0.21.8", "0.21.9", "0.21.10")
assert archive.name == f"ISO-WCX-v{candidate_version}.zip"
if candidate_version != "0.21.3":
    assert "TC_QA_EXPECTED_SHA256" in os.environ
# The historical QA workflow retains its fixed digest. The new publisher
# supplies the verified exact candidate digest through its read-only QA job.
expected_digest = os.environ.get(
    "TC_QA_EXPECTED_SHA256",
    "ce5cccdbe57ebe074c793f89e2c5bf1afd96e3dfe09b52ad3a1d97b1a462859e",
)
assert re.fullmatch(r"[0-9a-f]{64}", expected_digest)
assert h.digest(archive) == expected_digest
assert ROOT.is_relative_to(Path(os.environ["RUNNER_TEMP"]).resolve())
assert exe.is_relative_to(Path(os.environ["RUNNER_TEMP"]).resolve())

CLEAN = ("[Configuration]\nUseIniInProgramDir=7\nLanguageIni=\n"
         "FirstTime=0\nFirstTimeZIP=0\nFirstTimeUnpack=0\n"
         "Savepanels=0\nSavepath=0\n").encode("ascii")


class CleanHost(h.Host):
    def __init__(self, exe, root, source, target, ini_bytes=None):
        self.exe, self.root, self.source, self.archive = exe, root, source, target
        self.root.mkdir()
        self.env = dict(os.environ)
        self.env["LOCALAPPDATA"] = str(root / "Local")
        self.env["APPDATA"] = str(root / "Roaming")
        Path(self.env["LOCALAPPDATA"]).mkdir()
        Path(self.env["APPDATA"]).mkdir()
        self.log = Path(self.env["LOCALAPPDATA"]) / "ISO-WCX/Logs/operations.jsonl"
        self.ini = root / "wincmd.ini"
        self.ini.write_bytes(CLEAN if ini_bytes is None else ini_bytes)
        self.expect_open = ini_bytes is not None
        inc = next(p for p in exe.parent.iterdir() if p.name.lower() == "totalcmd.inc")
        self.commands = dict(re.findall(r"(?m)^(cm_\w+)=(\d+)", inc.read_text(encoding="latin1")))
        self.proc = subprocess.Popen(
            [str(exe), "/N", f"/I={self.ini}", f"/F={root / 'wcx_ftp.ini'}",
             f"/L={source}", f"/R={target}"], env=self.env)
        self.main = None

    def wait_open(self):
        if self.expect_open:
            super().wait_open()


def parse_ini(raw):
    # TC's ordinary INI can use the Windows ANSI code page, including
    # localized default toolbar paths. Respect BOMs, otherwise use ACP.
    if raw.startswith((b"\xff\xfe", b"\xfe\xff")):
        text = raw.decode("utf-16")
    elif raw.startswith(b"\xef\xbb\xbf"):
        text = raw.decode("utf-8-sig")
    else:
        text = raw.decode("mbcs", errors="strict")
    ini = configparser.RawConfigParser(strict=False)
    ini.read_string(text)
    return ini


def registration(value, dest):
    """TC may store only the path until the WCX has first been loaded."""
    match = re.fullmatch(r"(?:(\d+),)?(.+)", value.strip())
    if not match:
        raise RuntimeError("Empty WCX registration")
    caps = int(match[1]) if match[1] is not None else None
    path = re.sub(r"%COMMANDER_PATH%", lambda _: str(exe.parent),
                  match[2].strip().strip('"'), flags=re.I)
    actual = Path(path)
    if not actual.is_absolute():
        actual = exe.parent / actual
    if actual.resolve() not in {dest / "ISO-WCX.wcx", dest / "ISO-WCX.wcx64"}:
        raise RuntimeError("Unexpected registered WCX path: " + repr(value))
    return caps


def current_dialog(w):
    """Ignore only HWNDs that demonstrably disappeared during enumeration."""
    try:
        if not win32gui.IsWindow(w.handle) or not win32gui.IsWindowVisible(w.handle):
            return None
        cls = win32gui.GetClassName(w.handle)
        if not cls:
            raise RuntimeError("Visible window has no class")
        return cls
    except pywintypes.error:
        if not win32gui.IsWindow(w.handle):
            return None
        raise


def selftest_ini():
    payload = "[PackerPlugins]\r\niso=159,C:\\ISO-WCX\\ISO-WCX.wcx\r\n[Configuration]\r\ncomment=ä\r\n"
    for encoded in (payload.encode("utf-16"), payload.encode("utf-8-sig"),
                    payload.encode("mbcs")):
        ini = parse_ini(encoded)
        assert ini.get("PackerPlugins", "iso") == r"159,C:\ISO-WCX\ISO-WCX.wcx"
        assert ini.get("Configuration", "comment") == "ä"
    print("PASS: INI encoding fixtures: ANSI, UTF-16, UTF-8 BOM", flush=True)


selftest_ini()


def click(w, labels):
    labels = {s.casefold() for s in labels}
    buttons = [c for c in h.controls(w) if h.is_button(c) and
               c.is_enabled() and c.is_visible() and
               h.text_of(c).replace("&", "").strip().casefold() in labels]
    if len(buttons) != 1:
        raise RuntimeError("Unknown installer buttons: " + h.all_text(w))
    print("INF dialog:", w.class_name(), repr(h.text_of(w)),
          "confirm", repr(h.text_of(buttons[0])), flush=True)
    h.post(buttons[0].handle, 0x00F5)


def install():
    source = ROOT / "downloads"
    target = ROOT / "empty"
    source.mkdir()
    target.mkdir()
    # Test the real INF default, without changing the destination in the
    # dialog. The official TC executable is in the isolated runner tree.
    dest = exe.parent / "plugins" / "wcx" / "ISO-WCX"
    assert dest.is_relative_to(Path(os.environ["RUNNER_TEMP"]).resolve())
    assert not dest.exists(), "Installer destination is not fresh"
    helper = os.environ.get("TC_QA_HANDOFF_HELPER")
    if helper:
        # Start in a different directory with a decoy. The real handoff,
        # rather than the QA caret helper, must select the verified ZIP.
        zip_dir = ROOT / "verified update \u05d3\u05dc"
        zip_dir.mkdir()
        selected_zip = zip_dir / archive.name
        (source / "aaa-decoy.txt").write_text("not an installer", encoding="ascii")
    else:
        selected_zip = source / archive.name
    shutil.copyfile(archive, selected_zip)
    instance = CleanHost(exe, ROOT / "install-host", source, target)
    seen = set()
    phases = set()
    confirmed_extensions = set()
    quiet_since = None
    with zipfile.ZipFile(archive) as z:
        inf = parse_ini(z.read("pluginst.inf"))
    extensions = {ext.strip().casefold() for ext in
                  inf.get("plugininstall", "defaultextension").split(",")}
    assert {"iso", "udf", "wim"} <= extensions
    assert all(re.fullmatch(r"[a-z0-9]+", ext) for ext in extensions)
    arch = "x64" if exe.name.casefold() == "totalcmd64.exe" else "x86"
    selected = "ISO-WCX.wcx64" if arch == "x64" else "ISO-WCX.wcx"
    runtime = f"ISO-WCX-libwim-{arch}.dll"
    try:
        instance.startup()
        initial = parse_ini(instance.ini.read_bytes())
        if initial.has_section("PackerPlugins"):
            for ext in ("iso", "wim", "udf"):
                assert not initial.has_option("PackerPlugins", ext), "WCX pre-registered"
        if helper:
            import win32clipboard
            # The helper uses the exact production argument builder and
            # ShellExecuteW. No test-only navigation into the ZIP.
            instance.select_file(1, "aaa-decoy.txt")
            before_windows = {w.handle for w in h.DESK.windows(visible_only=True)
                              if w.class_name().upper() == "TTOTAL_CMD"}
            assert before_windows == {instance.main.handle}, "not an isolated TC desktop"
            subprocess.run([helper, str(exe), str(selected_zip)], check=True, timeout=15)
            def verified_zip_selected():
                if not instance.main.is_enabled() or instance.query(1000) != 1:
                    return False
                # Use TC itself to query the exact selected full path.
                # Never select or navigate as part of this observation.
                win32clipboard.OpenClipboard()
                try:
                    win32clipboard.EmptyClipboard()
                finally:
                    win32clipboard.CloseClipboard()
                instance.cmd("cm_CopyFullNamesToClip")
                def read():
                    try:
                        win32clipboard.OpenClipboard()
                        try:
                            if win32clipboard.IsClipboardFormatAvailable(13):
                                return win32clipboard.GetClipboardData(13)
                        finally:
                            win32clipboard.CloseClipboard()
                    except Exception:
                        return None
                try:
                    actual = h.wait_for("TC selected full filename", read, 3)
                    return actual.strip().strip('"').casefold() == str(selected_zip).casefold()
                except RuntimeError:
                    return False
            h.wait_for("native Update handoff selects exact ZIP outside archive", verified_zip_selected, 30)
            time.sleep(2)
            assert verified_zip_selected(), "selected ZIP changed after handoff"
            after_windows = {w.handle for w in h.DESK.windows(visible_only=True)
                             if w.class_name().upper() == "TTOTAL_CMD"}
            assert after_windows == before_windows, "Update opened an extra TC instance"
            assert not dest.exists(), "handoff installed without explicit Enter"
            assert h.digest(selected_zip) == expected_digest
            print("PASS: native Update selects verified ZIP in same TC instance, without installation", flush=True)
        else:
            instance.select_file(1, archive.name)
        hwnd = instance.query(1)
        h.post(hwnd, 0x100, 0x0D)
        h.post(hwnd, 0x101, 0x0D)

        def done():
            nonlocal quiet_since
            windows = instance.windows()
            modal = [w for w in windows if w.handle != instance.main.handle
                     and not instance.transient_hint(w) and w.is_enabled()]
            if modal or not instance.main.is_enabled():
                quiet_since = None
            live = set()
            for w in modal:
                cls = current_dialog(w)
                if cls is None:
                    continue
                try:
                    details = h.all_text(w)
                    title = h.text_of(w).casefold()
                    visible = {h.text_of(c).casefold() for c in h.controls(w)
                               if c.is_visible()}
                except Exception:
                    if current_dialog(w) is None:
                        continue
                    raise
                if current_dialog(w) != cls:
                    continue
                low = details.casefold()
                assoc = cls.casefold() == "tassociatedlg" and title == "associate"
                # TC may reuse a handle for the next extension. Distinguish
                # dialogs by the exact extension rather than handle alone.
                ext_set = visible & extensions if assoc else set()
                key = (w.handle, cls, tuple(sorted(ext_set)))
                live.add(key)
                if key in seen:
                    continue
                if ("archive contains" in low and "plugin" in low and
                        "iso-wcx" in low and "install" in low and
                        "confirm" not in phases):
                    click(w, {"Yes"})
                    phases.add("confirm")
                elif "confirm" in phases and "directory" not in phases:
                    # TCheckEditBox itself contains "edit" in its class
                    # name. Never count the top-level dialog as its own
                    # input. The observed path must be the exact safe default.
                    matching = []
                    for c in h.controls(w):
                        if c.handle == w.handle or not c.is_visible() or not c.is_enabled():
                            continue
                        value = h.text_of(c)
                        if value and value.casefold() == str(dest).casefold():
                            matching.append(c)
                    is_verified_tc_directory_dialog = (
                        w.class_name().casefold() == "tcheckeditbox" and
                        title.startswith(f"iso-wcx v{candidate_version} stable:") and
                        "&confirm overwrites" in low and bool(matching) and
                        not dest.exists())
                    if not is_verified_tc_directory_dialog:
                        raise RuntimeError("Unrecognized install destination: " + details +
                                           " controls=" + repr([(c.class_name(), h.text_of(c)) for c in h.controls(w) if c.is_visible()]))
                    click(w, {"OK"})
                    phases.add("directory")
                elif "directory" in phases and assoc:
                    expected_paths = {str(dest / n).casefold() for n in
                                      ("ISO-WCX.wcx", "ISO-WCX.wcx64")}
                    if (len(ext_set) != 1 or not (visible & expected_paths) or
                            not (dest / selected).is_file() or not (dest / runtime).is_file()):
                        raise RuntimeError("Unexpected WCX association: " + details)
                    ext = next(iter(ext_set))
                    if ext in confirmed_extensions:
                        raise RuntimeError("Repeated association for " + ext + ": " + details)
                    click(w, {"OK"})
                    confirmed_extensions.add(ext)
                    print("Confirmed INF extension:", ext, flush=True)
                elif ("directory" in phases and "iso-wcx" in low and
                      ("successfully installed" in low or "installation successful" in low)):
                    click(w, {"OK"})
                else:
                    if current_dialog(w) is None:
                        continue
                    raise RuntimeError("Unexpected INF dialog: " + cls + ": " + details)
                seen.add(key)
            seen.intersection_update(live)
            if modal or not instance.main.is_enabled():
                return False
            if not ({"confirm", "directory"} <= phases and
                    (dest / selected).is_file() and (dest / runtime).is_file()):
                quiet_since = None
                return False
            # Extraction is not installation completion. TC can return to
            # the main window briefly between association prompts (x86).
            # Require every expected persisted association or confirmed
            # prompt, followed by a quiet interval, before closing TC.
            try:
                current = parse_ini(instance.ini.read_bytes())
                persisted = {ext for ext in extensions
                             if current.has_option("PackerPlugins", ext)}
            except (OSError, UnicodeError, configparser.Error):
                persisted = set()
            if (confirmed_extensions | persisted) != extensions:
                quiet_since = None
                return False
            if quiet_since is None:
                quiet_since = time.monotonic()
            return time.monotonic() - quiet_since >= 3.0

        h.wait_for("real ZIP INF installation and all extension prompts", done, 180)
        instance.save_evidence()
        # A graceful exit is mandatory so TC persists the actual registration.
        h.post(instance.main.handle, 0x10)
        if instance.proc.wait(timeout=20) != 0:
            raise RuntimeError("TC failed graceful exit after INF installation")
        raw = instance.ini.read_bytes()
        ini = parse_ini(raw)
        print("Persisted INI sections:", ini.sections(), flush=True)
        for ext in sorted(extensions):
            val = ini.get("PackerPlugins", ext)
            print("Persisted WCX association:", ext, repr(val), flush=True)
            caps = registration(val, dest)
            if caps is not None and ext in {"iso", "udf", "wim"}:
                assert caps & 159 == 159, (ext, caps)
        if arch == "x64":
            print("TC x64 extension cache:", ini.get("PackerPlugins64", "exts", fallback=""), flush=True)
        with zipfile.ZipFile(archive) as z:
            for name in (selected, runtime):
                assert (dest / name).read_bytes() == z.read(name), name
        print("PASS: genuine INF installer, actual registration and exact installed architecture/runtime", arch, flush=True)
        return dest, raw
    except Exception:
        instance.save_evidence()
        raise
    finally:
        instance.stop()


installed, ini_bytes = install()

def offline_upgrade(ini_bytes):
    helper = Path(os.environ["TC_QA_OFFLINE_UPGRADE_HELPER"]).resolve()
    next_zip = ROOT.parent / "ISO-WCX-v0.21.5.zip"
    next_digest = "14048c39bd994e46d45222f75dbfb0f144f7ff0a1656a69d989f338fcd8c0c7e"
    assert candidate_version == "0.21.4" and h.digest(next_zip) == next_digest
    assert ROOT.parent == Path(os.environ["RUNNER_TEMP"]).resolve() / "iso-wcx-offline-upgrade"
    assert installed == exe.parent / "plugins" / "wcx" / "ISO-WCX"
    src = ROOT / "live-source"
    src.mkdir()
    image = ROOT / "live.iso"
    image.write_bytes(h.fixture(joliet=True) + bytes(9*h.B))
    instance = CleanHost(exe, ROOT / "live-host", src, image, ini_bytes)
    # Preserve a real installed directory, including an unrelated file.
    foreign = installed / "foreign-plugin.wcx"
    foreign.write_bytes(b"unrelated fixture sentinel")
    before = {p.name: h.digest(p) for p in installed.iterdir() if p.is_file()}
    command = [str(helper), "--install-real", str(archive), str(next_zip)]
    try:
        instance.startup()
        print("PASS: previous WCX loaded by real TC", flush=True)
        # Assert the worker refuses while TC still owns the old DLL.
        blocked = subprocess.run(command, capture_output=True, text=True, timeout=30)
        assert blocked.returncode == 10 and "BLOCKED:" in blocked.stdout, (blocked.stdout, blocked.stderr)
        assert not (ROOT.parent / "recovery").exists()
        assert before == {p.name: h.digest(p) for p in installed.iterdir() if p.is_file()}
        # Graceful close: no force-termination on the acceptance path.
        h.post(instance.main.handle, 0x10)
        assert instance.proc.wait(timeout=30) == 0, "TC did not close cleanly"
        raw = instance.ini.read_bytes()
        ini_digest = h.digest(instance.ini)
        previous = parse_ini(raw)
        # Both packages and their proofs pass through the native immutable
        # handoff into a real rundll32 process. No test-side DLL replacement.
        import win32api
        import win32event
        def native_worker(args, expected_exit):
            launcher = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        text=True)
            worker = None
            try:
                line = launcher.stdout.readline().strip()
                assert re.fullmatch(r"WORKER_PID [1-9][0-9]*", line), line
                pid = int(line.split()[1])
                worker = win32api.OpenProcess(0x00101000, False, pid)
                tail, _ = launcher.communicate(timeout=40)
                assert launcher.returncode == 0, tail
                assert win32event.WaitForSingleObject(worker, 180000) == 0, "worker did not finish"
                result = win32process.GetExitCodeProcess(worker)
                assert result == expected_exit, (result, expected_exit, tail)
            finally:
                if worker is not None:
                    worker.Close()
                # Fixture-only cleanup; never force-close real TC.
                if launcher.poll() is None:
                    launcher.kill()
                    launcher.wait(timeout=10)
        import win32process
        native_worker([str(helper), "--abandon-real", str(archive), str(next_zip)], 78)
        assert not (ROOT.parent / "recovery").exists()
        assert before == {p.name: h.digest(p) for p in installed.iterdir() if p.is_file()}
        assert h.digest(instance.ini) == ini_digest
        print("PASS: full-package native worker cancelled without installed writes", flush=True)
        native_worker(command, 77)
        print("PASS: full-package native rundll32 worker committed offline upgrade", flush=True)
        assert h.digest(instance.ini) == ini_digest, "offline upgrade changed active INI"
        assert foreign.read_bytes() == b"unrelated fixture sentinel"
        with zipfile.ZipFile(next_zip) as z:
            for name in before:
                if name != foreign.name:
                    assert (installed / name).read_bytes() == z.read(name), name
        lock_name = ".iso-wcx-update.lock"
        assert (installed / lock_name).read_bytes() == b""
        assert {p.name for p in installed.iterdir() if p.is_file()} == set(before) | {lock_name}
        # Relaunch the original executable with the SAME saved INI and
        # target. Startup rejects any unexpected modal, including Associate.
        os.environ["TC_QA_VERSION"] = "0.21.5"
        instance.env["TC_QA_VERSION"] = "0.21.5"
        # Archive the old process journal, not its diagnostics. The same
        # persisted INI is reused, while the new process must produce a
        # fresh successful open completion with exactly v0.21.5.
        assert instance.log.is_file()
        old_log = instance.log.with_name("operations-before-upgrade.jsonl")
        assert not old_log.exists()
        instance.log.rename(old_log)
        assert not instance.log.exists()
        assert h.verified_open(h.read_completed_records(old_log), "iso", "0.21.4")
        instance.main = None
        instance.proc = subprocess.Popen(
            [str(exe), "/N", f"/I={instance.ini}", f"/F={instance.root / 'wcx_ftp.ini'}",
             f"/L={src}", f"/R={image}"], env=instance.env)
        instance.startup()
        assert h.digest(next_zip) == next_digest
        print("PASS: updated WCX loaded in original TC with same INI, no Associate", flush=True)
        h.post(instance.main.handle, 0x10)
        assert instance.proc.wait(timeout=30) == 0, "updated TC did not close cleanly"
        after_raw = instance.ini.read_bytes()
        after = parse_ini(after_raw)
        # TC may itself update its capability cache at shutdown. It must
        # retain every real association and the same plugin paths.
        assert dict(after.items("PackerPlugins")) == dict(previous.items("PackerPlugins"))
        print("PASS: persisted associations unchanged across offline upgrade", flush=True)
        return after_raw
    except Exception:
        instance.save_evidence()
        raise
    finally:
        instance.stop()  # Test cleanup only; not production shutdown logic.

if os.environ.get("TC_QA_OFFLINE_UPGRADE_HELPER"):
    ini_bytes = offline_upgrade(ini_bytes)

# Reuse the actual persisted INI without writing or repairing a single
# association. Exercise independent readback in fresh TC processes.
def installed_host(exe, root, plugin, source, target):
    assert plugin == installed
    return CleanHost(exe, root, source, target, ini_bytes)

h.Host = installed_host
h.iso_case(exe, ROOT / "ISO", installed)
h.wim_case(exe, ROOT / "WIM", installed)

# Require the actual TC capability mask after the first genuine WCX
# load and edits, not before TC has populated its lazy capability cache.
for kind in ("ISO", "WIM"):
    after = parse_ini((ROOT / kind / "host" / "wincmd.ini").read_bytes())
    val = after.get("PackerPlugins", kind.casefold())
    caps = registration(val, installed)
    print("Post-load WCX capability:", kind, repr(val), flush=True)
    assert caps is not None and caps & 159 == 159, (kind, caps)

events = h.read_completed_records(ROOT / "WIM" / "host" / "Local" / "ISO-WCX" / "Logs" / "operations.jsonl")
direct = {"wim_direct_copy", "wim_direct_update", "wim_direct_append"}
for event in events:
    if event.get("event") == "complete" and event.get("action") == "pack" and event.get("code") == 0:
        stages = {e.get("stage") for e in events if e.get("op_id") == event["op_id"] and e.get("event") == "stage"}
        if direct <= stages and not stages.intersection({"apply", "capture", "export"}):
            print("PASS: actual installed optional Fast WIM engine used after restart", flush=True)
            break
else:
    raise RuntimeError("Installed optional runtime was not verified by a direct WIM operation")
print("PASS: exact candidate INF install and actual post-restart ISO/WIM editing", flush=True)
