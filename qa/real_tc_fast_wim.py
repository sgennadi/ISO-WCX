"""Actual TC 11.58 WIM Fast Engine acceptance (experimental RC, disposable images only)."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import traceback

import real_tc_host as tc
from real_tc_host import Host, digest, text_of, all_text

GIB = 1024**3
MIB = 1024**2
WIM_SIZE = 5*GIB + 65536
original_wait = tc.wait_for

def long_wait(description, fn, seconds=45):
    if description.startswith("actual "):
        seconds = max(seconds, 900)
    elif description in ("interactive Total Commander startup",
                         "real host WCX OpenArchive dispatch", "index2 files"):
        seconds = max(seconds, 240)
    return original_wait(description, fn, seconds)
tc.wait_for = long_wait

class LargeHost(Host):
    def __init__(self, *args):
        self.seen_open = False
        self.seen_edit = False
        super().__init__(*args)

    def windows(self):
        result = []
        for w in super().windows():
            title = text_of(w).casefold()
            cls = w.class_name().upper()
            if (self.archive.suffix.lower() == ".wim" and
                    title == f"ISO-WCX v{os.environ['TC_QA_VERSION']} | Opening WIM".casefold() and
                    (cls == "#32770" or cls.startswith("ISO_WCX_WIMPROGRESS_"))):
                if not self.seen_open:
                    self.seen_open = True
                    self.evidence(w, "open")
                # Never dismiss an open-progress window.
                continue
            if cls == "TDLG2FILEACTIONMIN" and not self.seen_edit:
                self.seen_edit = True
                self.evidence(w, "edit")
            result.append(w)
        return result

    def evidence(self, window, kind):
        print("VISIBLE PROGRESS", kind, all_text(window), flush=True)
        try:
            window.capture_as_image().save(self.root / f"window-progress-{kind}.png")
        except Exception as e:
            print("Screenshot failed:", e, flush=True)

    def wait_open(self):
        def opened():
            self.windows()
            return next((e for e in self.events()
                         if e.get("event") == "complete" and
                         e.get("action") == "open" and
                         e.get("format") == "wim" and
                         e.get("code") == 0 and
                         e.get("build") == os.environ["TC_QA_VERSION"]), None)
        event = long_wait("real host WCX OpenArchive dispatch", opened, 240)
        print("LARGE OPEN", event, "indicator observed:", self.seen_open, flush=True)
        if (self.archive.suffix.lower() == ".wim" and
                event.get("elapsed_ms", 0) >= 2000 and not self.seen_open):
            raise RuntimeError("Slow WIM open without observed progress window")

def make_large(path, size):
    # Distinct data markers across every 4 MiB, with bounded RAM use.
    zeros = bytes(4*MIB)
    with path.open("wb") as f:
        for at in range(0, size, len(zeros)):
            n = min(len(zeros), size-at)
            marker = f"ISO-WCX-QA:{at:016X}".encode("ascii")
            f.write((marker + zeros[len(marker):])[:n])
    assert path.stat().st_size == size
    return digest(path)

def dism(*args):
    subprocess.run(["dism.exe", "/English", *map(str, args)],
                   check=True, timeout=900)

def wim_case(exe, base, plugin):
    src, one, two = (base / n for n in ("src", "one", "two"))
    for p in (src, one, two):
        p.mkdir()
    (one / "HELLO.TXT").write_bytes(b"index1-unchanged")
    (two / "HELLO.TXT").write_bytes(b"index2-unchanged")
    expected = make_large(two / "BIG.BIN", WIM_SIZE)
    many = two / "MANY"
    many.mkdir()
    for i in range(12000):
        (many / f"{i:05}.txt").write_bytes(f"{i:08}".encode("ascii"))
    image = base / "install.wim"
    dism("/Capture-Image", f"/ImageFile:{image}", f"/CaptureDir:{one}",
         "/Name:One", "/Compress:none", "/CheckIntegrity")
    dism("/Append-Image", f"/ImageFile:{image}", f"/CaptureDir:{two}",
         "/Name:Two", "/CheckIntegrity")
    assert image.stat().st_size >= WIM_SIZE
    print("Actual WIM bytes:", image.stat().st_size, flush=True)
    shutil.rmtree(one)
    shutil.rmtree(two)
    payload = src / "EDIT.TXT"
    payload.write_bytes(b"Large WIM index2 edit")
    h = LargeHost(exe, base / "host", plugin, src, image)

    def fast_operation(command, operation, dialog, name=None):
        h.seen_edit = False
        prior = len(h.events())
        h.act(command, operation, dialog, name)
        fresh = h.events()[prior:]
        complete = [e for e in fresh if e.get("event")=="complete" and
                    e.get("action")==operation and e.get("code")==0 and
                    e.get("format")=="wim" and e.get("build")==os.environ["TC_QA_VERSION"]]
        assert len(complete)==1, "ambiguous completion"
        stages={e.get("stage") for e in fresh if e.get("event")=="stage" and
                e.get("op_id")==complete[0]["op_id"]}
        assert {"wim_direct_copy","wim_direct_update","wim_direct_append"} <= stages, stages
        assert not stages.intersection({"apply","capture","export"}), stages
        if complete[0]["elapsed_ms"] >= 2000 and not h.seen_edit:
            raise RuntimeError("Slow edit without observed progress: " + operation)
        print("PASS real TC direct engine", operation, complete[0]["elapsed_ms"], "ms", sorted(stages), flush=True)

    def verify(present):
        with tempfile.TemporaryDirectory(prefix="readback-", dir=base) as d:
            root = Path(d)
            snap = root / "verify.wim"
            shutil.copyfile(image, snap)
            for index in (1, 2):
                dest = root / f"applied-{index}"
                dest.mkdir()
                dism("/Apply-Image", f"/ImageFile:{snap}", f"/Index:{index}",
                     f"/ApplyDir:{dest}", "/CheckIntegrity")
                assert (dest / "HELLO.TXT").read_bytes() == (
                    b"index1-unchanged" if index == 1 else b"index2-unchanged")
                edited = dest / "EDIT.TXT"
                assert edited.exists() == (index == 2 and present)
                if edited.exists():
                    assert edited.read_bytes() == payload.read_bytes()
                if index == 2:
                    big = dest / "BIG.BIN"
                    assert big.stat().st_size == WIM_SIZE
                    assert digest(big) == expected
                    assert len(list((dest / "MANY").iterdir())) == 12000
                    for i in range(12000):
                        assert (dest / "MANY" / f"{i:05}.txt").read_bytes() == f"{i:08}".encode("ascii")
                else:
                    assert not (dest / "BIG.BIN").exists()
                    assert not (dest / "MANY").exists()
                shutil.rmtree(dest)

    try:
        h.startup()
        h.choose_image2()
        h.select_file(1, payload.name)
        fast_operation("cm_Copy", "pack", "copy")
        verify(True)
        payload.write_bytes(b"Large WIM index2 replacement")
        h.select_file(1, payload.name)
        fast_operation("cm_Copy", "pack", "copy")
        verify(True)
        h.select_file(2, payload.name)
        fast_operation("cm_Delete", "delete", "delete", payload.name)
        verify(False)
        assert not list(base.glob(".iso-wcx-edit-*"))
        print("PASS: actual TC >5 GiB WIM add/replace/delete, independent DISM readback of both indexes and SHA256, 12000 retained entries. Open progress observed:", h.seen_open, "edit progress observed:", h.seen_edit, flush=True)
        h.save_evidence()
    except Exception:
        h.save_evidence()
        raise
    finally:
        h.stop()

if __name__ == "__main__":
    exe, root, plugin = (Path(p).resolve() for p in sys.argv[1:4])
    if not os.environ.get("TC_QA_VERSION", "").startswith("0.21.3 RC1 B"):
        raise SystemExit("BLOCKED: exact RC build identity required")
    root.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(root).free < 40*GIB:
        raise SystemExit("BLOCKED: at least 40 GiB free workspace required")
    case = root / "WIM"
    case.mkdir(exist_ok=False)
    try:
        wim_case(exe, case, plugin)
    finally:
        if case.is_dir():
            for item in case.iterdir():
                if item.name!="host":
                    if item.is_dir():
                        shutil.rmtree(item)
                    else:
                        item.unlink()
