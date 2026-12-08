"""Real Total Commander UI acceptance, reused from frozen v0.21.2 QA.

Run only in a disposable interactive Windows VM. No WCX ABI test runner
is used. Never touches installed user configurations or production images.
Unknown dialogs or missing dispatch are failures, never synthetic passes.
"""
import ctypes as C
from ctypes import wintypes as W
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
import traceback

from pywinauto import Desktop
import win32clipboard
from tc_journal import read_completed_records, verified_open, validate_delete_confirmation

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))
from test_images import B
from test_iso_edit import fixture, read_image

U = C.WinDLL("user32", use_last_error=True)
U.SendMessageTimeoutW.argtypes = [
    W.HWND, W.UINT, W.WPARAM, W.LPARAM, W.UINT, W.UINT,
    C.POINTER(C.c_size_t)]
U.SendMessageTimeoutW.restype = W.LPARAM
U.PostMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]
U.PostMessageW.restype = W.BOOL
DESK = Desktop(backend="win32")
UIA = Desktop(backend="uia")


def wait_for(description, fn, seconds=45):
    until = time.monotonic() + seconds
    while time.monotonic() < until:
        result = fn()
        if result:
            return result
        time.sleep(.25)
    raise RuntimeError("Timeout: " + description)


def text_of(w):
    try:
        return w.window_text().strip()
    except Exception:
        return ""


def controls(w):
    return [w] + list(w.descendants())


def all_text(w):
    return " | ".join(filter(None, map(text_of, controls(w))))


def is_button(c):
    return ("button" in c.class_name().lower() or
            c.friendly_class_name().lower() == "button")


def button(w, labels):
    labels = {x.lower() for x in labels}
    for c in controls(w):
        if text_of(c).replace("&", "").strip().lower() in labels:
            if c.is_enabled() and c.is_visible() and is_button(c):
                c.click()
                return True
    return False


def accept_evaluation_prompt(w):
    """Click only the number visibly requested by the normal trial dialog."""
    if w.class_name().upper() != "TNASTYNAGSCREEN":
        return False
    visible = [c for c in controls(w) if c.is_visible()]
    # TC 11.58 can expose the requested number as a numeric label, with
    # the three choices as &1/&2/&3 buttons (no explanatory text in Win32).
    numbers = {text_of(c) for c in visible
               if not is_button(c) and text_of(c) in {"1", "2", "3"}}
    if len(numbers) != 1:
        try:
            uia = UIA.window(handle=w.handle).wrapper_object()
            numbers = {text_of(c) for c in controls(uia)
                       if c.is_visible() and not is_button(c)
                       and text_of(c) in {"1", "2", "3"}}
        except Exception:
            pass
    if len(numbers) != 1:
        raise RuntimeError("Cannot uniquely read normal evaluation prompt: " +
                           all_text(w))
    number = next(iter(numbers))
    if not button(w, {number}):
        raise RuntimeError("Requested evaluation button unavailable")
    print("Normal evaluation prompt accepted, displayed choice:", number,
          flush=True)
    return True


def send(hwnd, message, wp=0, lp=0):
    out = C.c_size_t()
    if not U.SendMessageTimeoutW(hwnd, message, wp, lp, 2, 3000,
                                 C.byref(out)):
        raise RuntimeError(f"Window message failed: {message}/{wp}")
    return C.c_ssize_t(out.value).value


def post(hwnd, message, wp=0, lp=0):
    if not U.PostMessageW(hwnd, message, wp, lp):
        raise RuntimeError(f"Cannot post window message {message}/{wp}")


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


def dism(*args):
    subprocess.run(["dism.exe", "/English", *map(str, args)],
                   check=True, timeout=180)


class Host:
    def __init__(self, exe, root, plugin, source, archive, *, existing_ini=None):
        self.exe, self.root, self.source, self.archive = exe, root, source, archive
        self.root.mkdir()
        self.env = dict(os.environ)
        self.env["LOCALAPPDATA"] = str(root / "Local")
        self.env["APPDATA"] = str(root / "Roaming")
        Path(self.env["LOCALAPPDATA"]).mkdir()
        Path(self.env["APPDATA"]).mkdir()
        self.log = Path(self.env["LOCALAPPDATA"]) / "ISO-WCX/Logs/operations.jsonl"
        ini = root / "wincmd.ini"
        if existing_ini is not None:
            if plugin is not None:
                raise ValueError("Use the actual installed INI without pre-registering")
            shutil.copyfile(existing_ini, ini)
        else:
            registrations = (
                f"iso=159,{plugin / 'ISO-WCX.wcx'}\n"
                f"wim=159,{plugin / 'ISO-WCX.wcx'}\n"
                if plugin is not None else "")
            ini.write_text(
                "[Configuration]\nUseIniInProgramDir=7\nLanguageIni=\n"
                "FirstTime=0\nFirstTimeZIP=0\nFirstTimeUnpack=0\n"
                "Savepanels=0\nSavepath=0\n"
                "[PackerPlugins]\n" + registrations, encoding="ascii")
        inc = next((p for p in exe.parent.iterdir()
                    if p.name.lower() == "totalcmd.inc"), None)
        if not inc:
            raise RuntimeError("Official command table not found")
        self.commands = dict(re.findall(r"(?m)^(cm_\w+)=(\d+)",
                                        inc.read_text(encoding="latin1")))
        self.proc = subprocess.Popen(
            [str(exe), "/N", f"/I={ini}", f"/F={root / 'wcx_ftp.ini'}",
             f"/L={source}", f"/R={archive}"], env=self.env)
        self.main = None

    def windows(self):
        if self.proc.poll() is not None:
            raise RuntimeError(f"TC exited with {self.proc.returncode}")
        return DESK.windows(process=self.proc.pid, visible_only=True)

    def save_evidence(self):
        for i, w in enumerate(DESK.windows(process=self.proc.pid,
                                           visible_only=True)):
            try:
                print("Window:", w.class_name(), all_text(w), flush=True)
                w.capture_as_image().save(self.root / f"window-{i}.png")
            except Exception as error:
                print("Window capture:", error, flush=True)

    @staticmethod
    def transient_hint(w):
        return w.class_name().lower() in {
            "hintwindow", "thintwindow", "ttooltip", "tooltips_class32"
        }

    def startup(self):
        quiet_since = None

        def ready():
            nonlocal quiet_since
            windows = self.windows()
            main = next((w for w in windows
                         if w.class_name().upper() == "TTOTAL_CMD"), None)
            for w in windows:
                if (main and w.handle == main.handle) or self.transient_hint(w):
                    continue
                quiet_since = None
                # Handle only the known first-run dialogs on the disposable
                # INI; do not modify the executable or license state.
                if accept_evaluation_prompt(w):
                    return False
                cls = w.class_name().upper()
                title = text_of(w).lower()
                if cls == "TICONLIBCHANGEDLG" and title == "icon library":
                    if not button(w, {"OK"}):
                        raise RuntimeError("Icon library confirmation unavailable")
                    print("Default icon library accepted", flush=True)
                    return False
                if cls == "TDLGCONFIGALL" and title == "configuration":
                    if not button(w, {"OK"}):
                        raise RuntimeError("Initial configuration confirmation unavailable")
                    print("Default first-run configuration accepted", flush=True)
                    return False
                if main and w.is_enabled():
                    raise RuntimeError("Unexpected startup dialog: " +
                                       cls + ": " + all_text(w))
            if main and main.is_enabled():
                now = time.monotonic()
                if quiet_since is None:
                    quiet_since = now
                # A briefly enabled main window between the initial icon
                # and configuration dialogs is not completed startup.
                if now - quiet_since >= 3.0:
                    self.main = main
                    return True
            else:
                quiet_since = None
            return False

        wait_for("interactive Total Commander startup", ready, 60)
        self.wait_open()
        print("Actual TC window", self.main.class_name(), text_of(self.main),
              "PID", self.proc.pid, flush=True)

    def query(self, number):
        return send(self.main.handle, 1074, number)

    def cmd(self, name):
        post(self.main.handle, 1075, int(self.commands[name]))

    def events(self):
        return read_completed_records(self.log)

    def open_event(self):
        self.windows()
        return verified_open(self.events(), self.archive.suffix.lstrip(".").lower(),
                             self.env.get("TC_QA_VERSION", "0.21.2"))

    def wait_open(self):
        wait_for("real host WCX OpenArchive dispatch", self.open_event, 45)

    def focus(self, side):
        self.cmd("cm_FocusLeft" if side == 1 else "cm_FocusRight")
        wait_for("expected source panel", lambda: self.query(1000) == side)

    def clipboard_name(self):
        win32clipboard.OpenClipboard()
        try:
            win32clipboard.EmptyClipboard()
        finally:
            win32clipboard.CloseClipboard()
        self.cmd("cm_CopyNamesToClip")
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
        return wait_for("TC selected name on clipboard", read, 5).strip()

    def select_file(self, side, expected):
        self.focus(side)
        first = self.query(1010 + side)
        count = self.query(1000 + side)
        if not 0 <= first < count <= 64:
            raise RuntimeError("Unexpected file-list bounds in disposable QA fixture")
        hwnd = self.query(side)
        if not hwnd:
            raise RuntimeError("TC file-list handle unavailable")
        # The ISO fixture contains a pre-existing file that may sort before
        # EDIT.TXT. Scan the bounded actual panel, not just its first file.
        # Clear prior multi-selection before asking TC for the current name.
        self.cmd("cm_ClearAll")
        for key in [0x24] + [0x28] * first:
            post(hwnd, 0x100, key)
            post(hwnd, 0x101, key)
        observed = []
        for index in range(first, count):
            wait_for("file caret", lambda: self.query(1006 + side) == index)
            selected = self.clipboard_name()
            observed.append(selected)
            if "\n" not in selected and "\r" not in selected and (
                    Path(selected).name.casefold() == expected.casefold()):
                print("Verified TC selection:", repr(selected), flush=True)
                return
            if index + 1 < count:
                post(hwnd, 0x100, 0x28)
                post(hwnd, 0x101, 0x28)
        raise RuntimeError(f"Expected file {expected!r} not found in panel: {observed!r}")

    def choose_image2(self):
        # Startup opens the WIM root, which has exactly two image folders.
        self.focus(2)
        hwnd = self.query(2)
        post(hwnd, 0x100, 0x23)
        post(hwnd, 0x101, 0x23)
        wait_for("second WIM folder caret", lambda:
                 self.query(1008) == self.query(1002) - 1)
        if self.clipboard_name().strip("\\/").lower() != "image2":
            raise RuntimeError("Second WIM index not selected")
        post(hwnd, 0x100, 0x0D)
        post(hwnd, 0x101, 0x0D)
        wait_for("index2 files", lambda: self.query(1012) >= 0, 60)

    def act(self, command, operation, expected_dialog, name=None):
        prior = len(self.events())
        print("Host command:", command, self.commands[command],
              "active panel:", self.query(1000), flush=True)
        self.cmd(command)
        touched = set()
        expected_format = self.archive.suffix.lstrip(".").lower()
        expected_target = expected_format + ":" + str(self.archive)
        if expected_format == "wim":
            expected_target += "/image2"

        def normalize_target(s):
            return s.replace("/", "\\").strip().casefold()

        def confirm(w, labels):
            # Post the standard button click asynchronously: synchronous
            # clicks can block in a nested overwrite/packing message loop.
            labels = {s.lower() for s in labels}
            candidates = [c for c in controls(w)
                          if c.is_visible() and c.is_enabled() and is_button(c)
                          and text_of(c).replace("&", "").strip().lower() in labels]
            if len(candidates) != 1:
                raise RuntimeError("Missing or ambiguous confirmation: " +
                                   w.class_name() + ": " + all_text(w))
            c = candidates[0]
            print("Host dialog:", w.class_name(), repr(text_of(w)),
                  "click", repr(text_of(c)), flush=True)
            w.set_focus()
            post(c.handle, 0x00F5)  # BM_CLICK on the actual TC button

        def done():
            fresh = self.events()[prior:]
            for e in fresh:
                if e.get("event") == "complete" and e.get("action") == operation:
                    if e.get("format") != expected_format or e.get("build") != os.environ.get("TC_QA_VERSION", "0.21.2"):
                        raise RuntimeError("Wrong WCX operation identity: " + json.dumps(e))
                    if e.get("code") != 0:
                        raise RuntimeError("WCX operation rejected: " + json.dumps(e))
                    # DeleteFilesW receives fully qualified names, not a
                    # separate archive subpath, and v0.21.2 journals index
                    # 0 for that API. Both WIM indexes are independently
                    # applied and compared after every operation below.
                    if (expected_format == "wim" and operation != "delete"
                            and e.get("image_index") != 2):
                        raise RuntimeError("Wrong WIM target index: " + json.dumps(e))
                    print("HOST PASS", command, json.dumps(e), flush=True)
                    return True
            windows = self.windows()
            # A handle can be reused by the next modal dialog; only remember
            # still-visible dialogs, keyed by handle and actual window class.
            live = {(w.handle, w.class_name().upper()) for w in windows}
            touched.intersection_update(live)
            for w in windows:
                if (w.handle == self.main.handle or not w.is_enabled()
                        or self.transient_hint(w)):
                    continue
                cls = w.class_name().upper()
                title = text_of(w).lower()
                key = (w.handle, cls)
                if key in touched:
                    continue
                if cls == "TDLG2FILEACTIONMIN":
                    # TC's non-confirmation operation progress window.
                    continue
                details = all_text(w)
                if expected_dialog == "copy" and cls == "TDLGZIP" and title == "pack files":
                    # Verify the exact selected archive and sub-index in the
                    # official pack dialog before allowing a write.
                    targets = [text_of(c) for c in controls(w)
                               if c.is_visible() and text_of(c).lower().startswith(
                                   expected_format + ":")]
                    if not any(normalize_target(t) == normalize_target(expected_target)
                               for t in targets):
                        raise RuntimeError("Wrong pack destination: " + repr(targets))
                    confirm(w, {"OK"})
                elif expected_dialog == "copy" and cls == "TOVERWRITEFORM":
                    # Only the single-file overwrite button, never all/skip.
                    confirm(w, {"Overwrite"})
                elif expected_dialog == "folder" and (
                        cls == "TCOMBOINPUT" or re.search(r"folder|directory|mkdir", title)):
                    # TC 11.58 displays its F7 input in a TComboInput dialog
                    # with title "Total Commander", not "Create directory".
                    # Its editable child can be nested inside a combo box.
                    edits = [c for c in controls(w)
                             if "edit" in c.class_name().lower()
                             and c.is_visible() and c.is_enabled()]
                    if len(edits) != 1:
                        raise RuntimeError("Unknown folder dialog: " + details +
                                           " classes=" + repr([(c.class_name(), text_of(c)) for c in controls(w) if c.is_visible()]))
                    edits[0].set_edit_text(name)
                    if text_of(edits[0]) != name:
                        raise RuntimeError("F7 folder name did not round-trip")
                    confirm(w, {"OK"})
                elif expected_dialog == "copy" and re.search(r"copy|pack|compress", title):
                    confirm(w, {"OK", "Copy", "Pack"})
                elif expected_dialog == "copy" and re.search(r"overwrite|replace|confirm", title):
                    confirm(w, {"Overwrite", "Replace", "Yes"})
                elif expected_dialog == "delete" and cls == "#32770":
                    # The modal caption can be transient during creation.
                    # The complete dialog snapshot supplies a second title
                    # observation; still require the exact expected path.
                    relative = ("image2\\" if expected_format == "wim" else "") + name
                    validate_delete_confirmation(title, details, relative)
                    confirm(w, {"Yes"})
                elif re.search(r"progress|packing|processing|copying|deleting", title):
                    continue
                elif "wim" in title and not re.search(r"error|fail", title):
                    continue
                else:
                    raise RuntimeError(f"Unexpected operation dialog: expected={expected_dialog!r}, class={cls!r}, title={title!r}: {details}")
                touched.add(key)
            return False
        wait_for(f"actual {command} dispatch and WCX completion", done, 120)
        wait_for("TC returned to main window", lambda: self.main.is_enabled(), 30)

    def stop(self):
        try:
            if self.main and self.proc.poll() is None:
                post(self.main.handle, 0x10)
                self.proc.wait(timeout=15)
        except Exception:
            self.proc.terminate()
            self.proc.wait(timeout=15)
        finally:
            if self.proc.poll() is None:
                self.proc.terminate()
                self.proc.wait(timeout=15)


def iso_case(exe, base, plugin, *, existing_ini=None):
    base.mkdir()
    src = base / "src"
    src.mkdir()
    image = base / "fixture.iso"
    image.write_bytes(fixture(joliet=True) + bytes(9 * B))
    original = read_image(image, True)
    payload = src / "EDIT.TXT"
    payload.write_bytes(b"TC-add-unique")
    h = Host(exe, base / "host", plugin, src, image, existing_ini=existing_ini)
    try:
        h.startup()
        for data in (b"TC-add-unique", b"TC-replace-unique"):
            payload.write_bytes(data)
            h.select_file(1, payload.name)
            h.act("cm_Copy", "pack", "copy")
            for joliet in (False, True):
                assert read_image(image, joliet)["EDIT.TXT"] == data
        h.focus(2)
        h.act("cm_MkDir", "mkdir", "folder", "ZZQA")
        for joliet in (False, True):
            assert "ZZQA/" in read_image(image, joliet)
        h.select_file(2, "EDIT.TXT")
        h.act("cm_Delete", "delete", "delete", "EDIT.TXT")
        for joliet in (False, True):
            assert "EDIT.TXT" not in read_image(image, joliet)
        final = read_image(image, True)
        assert all(final.get(k) == v for k, v in original.items())
        assert not list(base.glob(".iso-wcx-edit-*"))
        print("PASS: real TC ISO F5 add/replace, F7, Delete; both namespaces",
              flush=True)
    except Exception:
        h.save_evidence()
        raise
    finally:
        h.stop()


def boot_iso_case(exe, base, plugin):
    """Bounded bootable ISO, real GUI edits with independent boot-byte checks."""
    from test_iso_edit import emulated_boot_fixture
    base.mkdir()
    src = base / "src"
    src.mkdir()
    image = base / "boot.iso"
    original = emulated_boot_fixture(2)
    image.write_bytes(original)
    initial = read_image(image)
    payload = src / "EDIT.TXT"
    payload.write_bytes(b"boot-iso-add")
    def verify(data, folder=False):
        raw = image.read_bytes()
        assert raw[24*B:len(original)] == original[24*B:], "boot extent changed"
        entries = read_image(image)
        expected = dict(initial)
        if data is not None:
            expected["EDIT.TXT"] = data
        if folder:
            expected["ZZQA/"] = None
        assert entries == expected, entries.keys()
        assert not list(base.glob(".iso-wcx-edit-*"))
    h = Host(exe, base / "host", plugin, src, image)
    try:
        h.startup()
        for data in (b"boot-iso-add", b"boot-iso-replacement"):
            payload.write_bytes(data)
            h.select_file(1, payload.name)
            h.act("cm_Copy", "pack", "copy")
            verify(data)
        h.focus(2)
        h.act("cm_MkDir", "mkdir", "folder", "ZZQA")
        verify(data, True)
        h.select_file(2, payload.name)
        h.act("cm_Delete", "delete", "delete", payload.name)
        verify(None, True)
        h.save_evidence()
        print("PASS: real TC bootable ISO F5 add/replace, F7, Delete; preserved El Torito catalog and full emulated boot extent", flush=True)
    except Exception:
        h.save_evidence()
        raise
    finally:
        h.stop()


def bridge_case(exe, base, plugin):
    """AOMEI-like read-only bridge payload replacement; exact image bytes."""
    from test_udf_bridge_edit import descriptor_bridge
    base.mkdir()
    src = base / "src"
    src.mkdir()
    image = base / "bridge.iso"
    baseline = descriptor_bridge(boot=True, udf_only=True, boot_count=4)
    image.write_bytes(baseline)
    payload = src / "hello"
    payload.write_bytes(b"EARTH")
    h = Host(exe, base / "host", plugin, src, image)
    try:
        h.startup()
        for data in (b"EARTH", b"RENEW"):
            payload.write_bytes(data)
            h.select_file(1, payload.name)
            h.act("cm_Copy", "pack", "copy")
            expected = bytearray(baseline)
            expected[303*B:303*B+5] = data
            assert image.read_bytes() == expected, "bridge payload or protected bytes changed unexpectedly"
            assert read_image(image) == {}
            assert not list(base.glob(".iso-wcx-edit-*"))
        h.save_evidence()
        print("PASS: real TC bootable ISO/UDF Bridge F5 twice; entire image byte-exact except intended UDF payload", flush=True)
    except Exception:
        h.save_evidence()
        raise
    finally:
        h.stop()


def wim_case(exe, base, plugin, *, existing_ini=None, require_direct=False):
    base.mkdir()
    src, one, two = (base / n for n in ("src", "one", "two"))
    for p in (src, one, two):
        p.mkdir()
    (one / "HELLO.TXT").write_bytes(b"index1-untouched")
    (two / "HELLO.TXT").write_bytes(b"index2-untouched")
    image = base / "fixture.wim"
    dism("/Capture-Image", f"/ImageFile:{image}", f"/CaptureDir:{one}",
         "/Name:One", "/Compress:fast", "/CheckIntegrity")
    dism("/Append-Image", f"/ImageFile:{image}", f"/CaptureDir:{two}",
         "/Name:Two", "/CheckIntegrity")
    payload = src / "EDIT.TXT"
    payload.write_bytes(b"TC-wim-add")
    serial = 0

    def verify(data, folder=False):
        nonlocal serial
        serial += 1
        snap = base / f"verify-{serial}.wim"
        shutil.copyfile(image, snap)
        for index in (1, 2):
            dest = base / f"applied-{serial}-{index}"
            dest.mkdir()
            dism("/Apply-Image", f"/ImageFile:{snap}", f"/Index:{index}",
                 f"/ApplyDir:{dest}", "/CheckIntegrity")
            assert (dest / "HELLO.TXT").read_bytes() == (
                b"index1-untouched" if index == 1 else b"index2-untouched")
            edited = dest / "EDIT.TXT"
            if index == 1 or data is None:
                assert not edited.exists()
            else:
                assert edited.read_bytes() == data
            assert (dest / "ZZQA").is_dir() == (index == 2 and folder)

    h = Host(exe, base / "host", plugin, src, image, existing_ini=existing_ini)
    try:
        h.startup()
        h.choose_image2()
        for data in (b"TC-wim-add", b"TC-wim-replace"):
            payload.write_bytes(data)
            h.select_file(1, payload.name)
            prior = len(h.events())
            h.act("cm_Copy", "pack", "copy")
            if require_direct:
                fresh = h.events()[prior:]
                completed = [e for e in fresh if e.get("event") == "complete"
                             and e.get("action") == "pack" and e.get("code") == 0]
                assert len(completed) == 1
                stages = {e.get("stage") for e in fresh if e.get("event") == "stage"
                          and e.get("op_id") == completed[0]["op_id"]}
                assert {"wim_direct_copy", "wim_direct_update", "wim_direct_append"} <= stages, stages
                print("PASS installed runtime WIM direct route", sorted(stages), flush=True)
            verify(data)
        h.focus(2)
        h.act("cm_MkDir", "mkdir", "folder", "ZZQA")
        verify(b"TC-wim-replace", True)
        h.select_file(2, "EDIT.TXT")
        h.act("cm_Delete", "delete", "delete", "EDIT.TXT")
        verify(None, True)
        assert not list(base.glob(".iso-wcx-edit-*"))
        print("PASS: real TC WIM index2 F5 add/replace, F7, Delete; "
              "independent DISM readback of both indexes", flush=True)
    except Exception:
        h.save_evidence()
        raise
    finally:
        h.stop()


if __name__ == "__main__":
    exe, root, plugin = (Path(x).resolve() for x in sys.argv[1:4])
    print("Host executable:", exe.name, "SHA256", digest(exe), flush=True)
    root.mkdir(parents=True, exist_ok=True)
    failures = []
    for kind, run in (("ISO", iso_case), ("ISO-BOOT", boot_iso_case),
                      ("ISO-UDF-BRIDGE", bridge_case), ("WIM", wim_case)):
        try:
            run(exe, root / kind, plugin)
        except Exception:
            traceback.print_exc()
            failures.append(kind)
    if failures:
        raise SystemExit("FAILED or BLOCKED real host cases: " + ", ".join(failures))
    print("PASS: real Total Commander ISO, bootable ISO, ISO/UDF Bridge and WIM host acceptance")
