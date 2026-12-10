"""Real TC Export Image Structure acceptance; disposable Windows CI only.

Exercises actual Alt+F5 -> Configure -> Export without packing or directly
calling the WCX ABI. Both input ISO hashes must remain unchanged.
"""
import os
from pathlib import Path
import sys
import winreg

import real_tc_host as h
import win32gui
from pywinauto.controls.win32_controls import ComboBoxWrapper


class FilesystemHost(h.Host):
    def wait_open(self):
        pass  # Both panes start in ordinary filesystem directories.


def modal(host, title, cls=None):
    def find():
        matches = [w for w in host.windows()
                   if w.handle != host.main.handle and w.is_enabled() and
                   title(h.text_of(w)) and
                   (cls is None or w.class_name().casefold() == cls.casefold())]
        if len(matches) > 1:
            raise RuntimeError("Ambiguous dialog: " + repr([h.all_text(w) for w in matches]))
        return matches[0] if matches else None
    return h.wait_for("expected TC dialog", find, 30)


def click_named(w, names):
    names = {s.casefold() for s in names}
    matches = [c for c in h.controls(w) if h.is_button(c) and
               c.is_enabled() and c.is_visible() and
               h.text_of(c).replace("&", "").strip().casefold() in names]
    if len(matches) != 1:
        raise RuntimeError("Expected a unique button: " + h.all_text(w))
    h.post(matches[0].handle, 0x00F5)


def click_id(w, ident):
    hwnd = win32gui.GetDlgItem(w.handle, ident)
    if not hwnd or not win32gui.IsWindowEnabled(hwnd):
        raise RuntimeError("Missing enabled settings control " + str(ident))
    h.post(hwnd, 0x00F5)


def select_iso_packer(w):
    matches = []
    for c in w.descendants():
        if not c.is_visible() or not c.is_enabled() or "combobox" not in c.class_name().casefold():
            continue
        combo = ComboBoxWrapper(c.handle)
        try:
            indexes = [i for i, s in enumerate(combo.item_texts())
                       if s.strip().casefold() == "iso"]
        except (RuntimeError, OSError):
            continue
        if len(indexes) == 1:
            matches.append((combo, indexes[0]))
    if len(matches) != 1:
        raise RuntimeError("ISO packer dropdown unavailable: " + h.all_text(w))
    combo, index = matches[0]
    # Let TC's own selection handler enable Configure.
    assert h.send(combo.handle, 0x014E, index) == index
    parent = win32gui.GetParent(combo.handle)
    ident = win32gui.GetDlgCtrlID(combo.handle)
    h.send(parent, 0x0111, (1 << 16) | (ident & 0xffff), combo.handle)


def filename_edit(w, expected):
    # Explorer may hide known extensions in both Open and Save dialogs.
    # Accept an exact stem only in the expected directory. A successful
    # test still requires opening without retyping and checking the exact
    # report filename, size and source hashes below.
    allowed = {str(expected).casefold(), expected.name.casefold()}
    expected_dir = "Address: " + str(expected.parent)
    if any(h.text_of(c).casefold() == expected_dir.casefold()
           for c in h.controls(w)):
        allowed.add(expected.stem.casefold())
    matches = [c for c in w.descendants()
               if c.class_name().casefold() == "edit" and c.is_visible() and
               h.text_of(c).strip('"').casefold() in allowed]
    if len(matches) != 1:
        raise RuntimeError(f"Filename not preselected: {expected!s}; " + h.all_text(w))
    return matches[0]


def export_case(exe, root, plugin, side, selected_name, other_name=None):
    root.mkdir()
    left, right = root / "left", root / "right"
    left.mkdir()
    right.mkdir()
    selected = (left if side == 1 else right) / selected_name
    other = selected.parent / other_name if other_name else selected
    selected.write_bytes(h.fixture(joliet=True) + bytes(9 * h.B))
    if other != selected:
        other.write_bytes(h.fixture(joliet=True) + bytes(10 * h.B))
    decoy = selected.with_name("aaa-unselected.iso")
    decoy.write_bytes(h.fixture(joliet=True) + bytes(11 * h.B))
    before = {p: h.digest(p) for p in {selected, other, decoy}}
    host = FilesystemHost(exe, root / "host", plugin, left, right)
    try:
        host.startup()
        host.select_file(side, selected.name)
        host.cmd("cm_PackFiles")
        pack = modal(host, lambda t: t.casefold() == "pack files", "TDLGZIP")
        select_iso_packer(pack)
        click_named(pack, {"Configure", "Configure...", "Configure\u2026"})
        settings = modal(host, lambda t: t.startswith("ISO-WCX ") and t.endswith(" - Settings"), "#32770")
        click_id(settings, 4105)
        picker = modal(host, lambda t: t == "ISO-WCX - Select image to inspect", "#32770")
        edit = filename_edit(picker, selected)
        print("PASS: actual TC preselected caret", side, repr(h.text_of(edit)), flush=True)
        if other != selected:
            edit.set_edit_text(str(other))
        click_named(picker, {"Open"})
        save = modal(host, lambda t: t == "ISO-WCX - Export Image Structure", "#32770")
        report = other.with_name(other.stem + "-ISO-WCX-Structure.txt")
        filename_edit(save, report)
        click_named(save, {"Save"})
        h.wait_for("actual metadata report written", lambda: report.is_file(), 45)
        body = report.read_text(encoding="utf-8-sig")
        assert "Image filename: " + other.name in body.splitlines(), body[:400]
        assert "Image size bytes: " + str(other.stat().st_size) in body.splitlines()
        assert "Image modified: no" in body.splitlines()
        assert all(h.digest(p) == digest for p, digest in before.items())
        done = modal(host, lambda t: t == "ISO-WCX Export Image Structure")
        # TaskDialog uses IDNO/Close; the legacy MessageBox uses IDNO/No.
        # Never select Open report (IDYES) or dismiss an error as success.
        click_named(done, {"Close", "No"})
        h.wait_for("settings enabled", settings.is_enabled, 20)
        click_id(settings, 2)
        h.wait_for("pack dialog enabled", pack.is_enabled, 20)
        click_named(pack, {"Cancel"})
        h.wait_for("TC returned to main", host.main.is_enabled, 20)
        assert all(h.digest(p) == digest for p, digest in before.items())
        print("PASS: real TC read-only report", other.name, flush=True)
    except Exception:
        host.save_evidence()
        raise
    finally:
        host.stop()


if __name__ == "__main__":
    exe, root, plugin = (Path(x).resolve() for x in sys.argv[1:4])
    runner = Path(os.environ["RUNNER_TEMP"]).resolve()
    assert os.environ.get("GITHUB_ACTIONS") == "true"
    assert root.is_relative_to(runner) and exe.is_relative_to(runner)
    root.mkdir()
    # Prevent unrelated update prompts in the disposable runner.
    with winreg.CreateKeyEx(winreg.HKEY_CURRENT_USER,
                            r"Software\ISO-WCX\Updates", 0,
                            winreg.KEY_QUERY_VALUE | winreg.KEY_SET_VALUE) as key:
        try:
            old = winreg.QueryValueEx(key, "AutoCheck")
        except FileNotFoundError:
            old = None
        winreg.SetValueEx(key, "AutoCheck", 0, winreg.REG_DWORD, 0)
        try:
            export_case(exe, root / "left", plugin, 1, "caret-left.iso")
            export_case(exe, root / "right", plugin, 2,
                        "caret-\u05d3\u05dc.iso")
            export_case(exe, root / "manual-override", plugin, 2,
                        "caret-\u05d3\u05dc.iso", "different.iso")
        finally:
            if old is None:
                winreg.DeleteValue(key, "AutoCheck")
            else:
                winreg.SetValueEx(key, "AutoCheck", 0, old[1], old[0])
    print("PASS: real Total Commander export, both panes, Unicode and manual override")
