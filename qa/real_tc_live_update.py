"""Actual TC Settings -> Install update -> automatic restart.

CI-only two-build fixture. Never invokes WCX exports directly, patches a
loaded DLL, replaces an association, dismisses an Associate dialog or
manually restarts TC to make the update appear successful.
"""
import configparser
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import zipfile

import real_tc_host as h
from real_tc_export_selection import FilesystemHost, modal, click_id, click_named, select_iso_packer
import win32api
import win32event
import win32process
import win32gui

class RestartedProcess:
    def __init__(self, pid):
        self.pid = pid
        self.handle = win32api.OpenProcess(0x00101411, False, pid)

    def poll(self):
        result = win32process.GetExitCodeProcess(self.handle)
        return None if result == 259 else result

    @property
    def returncode(self):
        return self.poll()

    def wait(self, timeout):
        result = win32event.WaitForSingleObject(self.handle, int(timeout*1000))
        if result != 0:
            raise subprocess.TimeoutExpired("restarted TC", timeout)
        return self.poll()

    def terminate(self):
        win32api.TerminateProcess(self.handle, 1)  # Only test cleanup.

    def close(self):
        self.handle.Close()

def associations(path):
    raw = path.read_bytes()
    encoding = "utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else (
        "utf-8-sig" if raw.startswith(b"\xef\xbb\xbf") else "mbcs")
    ini = configparser.RawConfigParser(strict=False)
    ini.read_string(raw.decode(encoding))
    return dict(ini.items("PackerPlugins"))

def assert_bytes(plugin, archive, foreign):
    with zipfile.ZipFile(archive) as z:
        expected = set(z.namelist())
        assert all((plugin / n).read_bytes() == z.read(n) for n in expected)
    names = {p.name for p in plugin.iterdir()}
    assert names <= expected | {foreign.name, ".iso-wcx-update.lock"}, names
    assert foreign.read_bytes() == b"unrelated plugin sentinel"

def open_settings(host, version):
    host.select_file(1, "selected.iso")
    host.cmd("cm_PackFiles")
    pack = modal(host, lambda t: t.casefold() == "pack files", "TDLGZIP")
    select_iso_packer(pack)
    click_named(pack, {"Configure", "Configure...", "Configure\u2026"})
    settings = modal(host, lambda t: t == f"ISO-WCX v{version} - Settings", "#32770")
    return pack, settings

def find_update_button(settings):
    hwnd = win32gui.GetDlgItem(settings.handle, 4103)
    return hwnd and win32gui.IsWindowEnabled(hwnd)

def dialog_text(window):
    # TaskDialogIndirect draws its heading and explanatory text in
    # controls whose captions are not exposed by the classic Win32
    # backend. Read both accessibility trees, as for TC's trial dialog.
    # Never substitute expected text when a dialog cannot be inspected.
    visible = [h.text_of(c) for c in h.controls(window) if c.is_visible()]
    try:
        uia = h.UIA.window(handle=window.handle).wrapper_object()
        for c in h.controls(uia):
            if c.is_visible():
                visible.extend((h.text_of(c), c.element_info.name or ""))
    except Exception as error:
        # A closing/initializing dialog can temporarily be unavailable.
        # The caller waits for real matching text, not merely a title.
        print("UIA dialog observation:", str(error), flush=True)
    return " | ".join(dict.fromkeys(t for t in visible if t))

def verify_dialog(host, settings):
    click_id(settings, 4103)
    warning = modal(host, lambda t: t == "ISO-WCX Update")
    def verified():
        body = dialog_text(warning)
        if "No trusted release key" in body and "SHA-256" in body and (
                "not publisher identity" in body):
            return body
        return None
    try:
        body = h.wait_for("actual checksum-only consent text via accessibility", verified, 15)
    except RuntimeError as error:
        raise RuntimeError("Cannot verify actual Update warning: " + dialog_text(warning)) from error
    print("Verified Update consent:", body, flush=True)
    return warning

def read_worker_report(stage):
    # The native worker creates result.txt with share mode 0, writes and
    # flushes it, then closes the handle. The pathname can be visible
    # before Windows allows a reader to open it. Poll within the existing
    # acceptance deadlines instead of aborting on that transient race.
    try:
        return (stage / "result.txt").read_text(encoding="utf-8")
    except (FileNotFoundError, PermissionError):
        return None

def committed_worker_report(stage):
    text = read_worker_report(stage)
    if text is None:
        return False
    if text not in {
        "all replacement members verified and committed",
        "committed journal and replacement readback verified",
    }:
        raise RuntimeError("Offline worker refused or rolled back: " + repr(text))
    return True

def restart_window(original_pid, exe, stages):
    for stage in stages():
        committed_worker_report(stage)
    for w in h.DESK.windows(visible_only=True):
        if w.class_name().casefold() == "tassociatedlg":
            raise RuntimeError("Unexpected Associate dialog during live upgrade")
        if w.class_name().upper() != "TTOTAL_CMD":
            continue
        pid = w.process_id()
        if pid == original_pid:
            continue
        candidate = RestartedProcess(pid)
        image = Path(win32process.GetModuleFileNameEx(candidate.handle, 0))
        if image.resolve() == exe.resolve():
            return candidate
        candidate.close()
    return None

def main():
    exe, root, releases, evidence = (Path(p).resolve() for p in sys.argv[1:5])
    assert os.environ.get("GITHUB_ACTIONS") == "true"
    assert root.name.startswith("ISO-WCX-Live-QA-")
    assert root.parent == Path(os.environ["ProgramFiles"]).resolve()
    assert exe.is_relative_to(root)
    assert releases.is_relative_to(Path(os.environ["RUNNER_TEMP"]).resolve())
    evidence.mkdir(parents=True, exist_ok=True)
    old = releases / "v0.21.10/ISO-WCX-v0.21.10.zip"
    new = releases / "v0.21.11/ISO-WCX-v0.21.11.zip"
    for path in (old, new):
        expected = (path.parent / "SHA256SUMS.txt").read_text().split()[0]
        assert h.digest(path) == expected
    plugin = exe.parent / "plugins/wcx/ISO-WCX"
    plugin.mkdir(parents=True)
    with zipfile.ZipFile(old) as z:
        assert all("/" not in n and "\\" not in n for n in z.namelist())
        for n in z.namelist():
            (plugin / n).write_bytes(z.read(n))
    foreign = plugin / "unrelated.wcx"
    foreign.write_bytes(b"unrelated plugin sentinel")
    # Use real TC with a disposable INI, initially associated to the old
    # WCX. Fresh genuine INF installation is covered by the other CI lane.
    source, target = root / "left", root / "right"
    source.mkdir()
    target.mkdir()
    image = source / "selected.iso"
    image.write_bytes(h.fixture(joliet=True) + bytes(9*h.B))
    before_image = h.digest(image)
    os.environ["ISO_WCX_QA_RELEASES"] = str(releases)
    os.environ["TC_QA_VERSION"] = "0.21.10"
    host = FilesystemHost(exe, root / "host", plugin, source, target)
    ini = host.root / "wincmd.ini"
    stages = lambda: list(plugin.parent.glob(".iso-wcx-worker-*"))
    restarted = None
    try:
        host.startup()
        original_pid = host.proc.pid
        pack, settings = open_settings(host, "0.21.10")
        old_associations = associations(ini)
        click_id(settings, 4102)
        h.wait_for("Stable v0.21.11 available", lambda: find_update_button(settings) and
            "Latest Stable: v0.21.11" in h.all_text(settings), 45)

        warning = verify_dialog(host, settings)
        click_named(warning, {"Cancel", "No"})
        h.wait_for("cancelled update returns to Settings", settings.is_enabled, 15)
        assert host.proc.poll() is None and not stages()
        assert_bytes(plugin, old, foreign)
        print("PASS: actual Update cancellation leaves WCX and TC unchanged", flush=True)

        warning = verify_dialog(host, settings)
        click_named(warning, {"Install and restart", "Yes"})
        # No QA-side close of Settings, Pack Files or the TC main window.
        # Report a fallback dialog as a failure, rather than accepting it.
        def closed():
            if host.proc.poll() is not None:
                assert host.proc.returncode == 0, host.proc.returncode
                return True
            # The process can exit between poll() and window enumeration.
            # Use a direct desktop snapshot, then let the next iteration
            # verify the original process's actual exit code.
            for w in h.DESK.windows(process=original_pid, visible_only=True):
                if h.text_of(w) == "ISO-WCX Update" and w.is_enabled():
                    body = dialog_text(w)
                    if "Direct update unavailable" in body or "Stable update unavailable" in body or "Select verified ZIP" in body:
                        raise RuntimeError("Actual UI refused automatic update: " + body)
            return False
        h.wait_for("worker closes original TC gracefully", closed, 120)
        restarted = h.wait_for("worker automatically restarts original TC",
                               lambda: restart_window(original_pid, exe, stages), 180)
        host.proc = restarted
        host.main = None
        host.env["TC_QA_VERSION"] = "0.21.11"
        host.startup()
        assert restarted.pid != original_pid
        h.wait_for("durable commit report", lambda: any(
            committed_worker_report(s) for s in stages()), 30)
        assert len(stages()) == 1, stages()
        assert_bytes(plugin, new, foreign)
        assert h.digest(image) == before_image
        assert associations(ini) == old_associations, "association values changed"
        print("PASS: exact replacement, unchanged ISO and original associations", flush=True)

        # TC may restore a different saved panel by its own setting.
        # Navigate in the already restarted instance; do not restart it.
        subprocess.run([str(exe), "/O0", "/P=L", f"/L={source}"], check=True, timeout=15)
        pack, settings = open_settings(host, "0.21.11")
        click_id(settings, 2)
        h.wait_for("updated pack dialog enabled", pack.is_enabled, 20)
        click_named(pack, {"Cancel"})
        h.wait_for("updated TC ready", host.main.is_enabled, 20)
        assert associations(ini) == old_associations
        print("PASS: actual Settings displays v0.21.11 after automatic restart, no Associate", flush=True)
    except Exception:
        for i, w in enumerate(h.DESK.windows(visible_only=True)):
            try:
                print("Window:", w.class_name(),
                      dialog_text(w) if "ISO-WCX" in h.text_of(w) else h.all_text(w), flush=True)
                if w.class_name().upper() == "TTOTAL_CMD" or "ISO-WCX" in h.text_of(w):
                    w.capture_as_image().save(evidence / f"window-{i}.png")
            except Exception:
                pass
        for stage in stages():
            print("Worker stage files:", [p.name for p in stage.iterdir()], flush=True)
            try:
                result = read_worker_report(stage)
                print("Worker diagnostic:", result if result is not None
                      else "result.txt not yet readable", flush=True)
            except (OSError, UnicodeError) as error:
                print("Worker diagnostic unavailable:", repr(error), flush=True)
        raise
    finally:
        if host.proc.poll() is None:
            host.stop()
        if restarted is not None:
            restarted.close()

if __name__ == "__main__":
    main()
