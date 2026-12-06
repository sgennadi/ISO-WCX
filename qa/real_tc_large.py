"""Actual Total Commander large-image QA on the unchanged v0.21.2 ZIP."""
import gzip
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
UDF_SIZE = 4*GIB + 4*MIB + 4096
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
                    title.startswith("iso-wcx v0.21.2") and
                    title.endswith(" | opening wim") and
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
                         e.get("code") == 0 and
                         e.get("build") == "0.21.2"), None)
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

def wim_case(exe, base, plugin, seed):
    base.mkdir()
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
        h.act("cm_Copy", "pack", "copy")
        verify(True)
        h.select_file(2, payload.name)
        h.act("cm_Delete", "delete", "delete", payload.name)
        verify(False)
        assert not list(base.glob(".iso-wcx-edit-*"))
        print("PASS: actual TC >5 GiB WIM add/delete, independent DISM readback of both indexes and SHA256, 12000 retained entries. Open progress observed:", h.seen_open, "edit progress observed:", h.seen_edit, flush=True)
        h.save_evidence()
    except Exception:
        h.save_evidence()
        raise
    finally:
        h.stop()

def udf_case(exe, base, plugin, seed):
    base.mkdir()
    src = base / "src"
    src.mkdir()
    image = base / "large-udf.iso"
    with gzip.open(seed / "blank.iso.gz", "rb") as f, image.open("wb") as g:
        shutil.copyfileobj(f, g, 4*MIB)
    assert image.stat().st_size == 2780000*2048
    assert digest(image) == (seed / "blank.sha256").read_text().split()[0]
    seven = shutil.which("7z.exe") or str(Path(os.environ["ProgramFiles"]) / "7-Zip" / "7z.exe")
    assert Path(seven).is_file()
    payload = src / "BIG.BIN"
    expected = make_large(payload, UDF_SIZE)
    keep = src / "KEEP.TXT"
    keep.write_bytes(b"Independent UDF preservation check")
    h = LargeHost(exe, base / "host", plugin, src, image)

    def verify(expected_hash):
        with tempfile.TemporaryDirectory(prefix="udf-readback-", dir=base) as d:
            subprocess.run([seven, "x", "-y", "-o"+d, str(image)], check=True, timeout=900)
            assert (Path(d) / keep.name).read_bytes() == keep.read_bytes()
            big = Path(d) / payload.name
            if expected_hash is None:
                assert not big.exists()
            else:
                assert big.stat().st_size == UDF_SIZE
                assert digest(big) == expected_hash

    try:
        h.startup()
        h.select_file(1, keep.name)
        h.act("cm_Copy", "pack", "copy")
        h.select_file(1, payload.name)
        h.act("cm_Copy", "pack", "copy")
        verify(expected)
        print("PASS: actual TC UDF >4 GiB F5 add and independent 7-Zip SHA256", flush=True)
        with payload.open("r+b") as f:
            for at in (0, GIB, 2*GIB, 3*GIB, 4*GIB, UDF_SIZE-32):
                f.seek(at)
                f.write(f"REPLACED:{at:016X}".encode("ascii"))
        changed = digest(payload)
        assert changed != expected
        h.select_file(1, payload.name)
        h.act("cm_Copy", "pack", "copy")
        verify(changed)
        print("PASS: actual TC UDF >4 GiB replacement and independent 7-Zip SHA256", flush=True)
        h.select_file(2, payload.name)
        h.act("cm_Delete", "delete", "delete", payload.name)
        verify(None)
        assert not list(base.glob(".iso-wcx-edit-*"))
        print("PASS: actual TC UDF >4 GiB Delete; unrelated file intact", flush=True)
        h.save_evidence()
    except Exception:
        h.save_evidence()
        raise
    finally:
        h.stop()

if __name__ == "__main__":
    exe, root, plugin, seed = (Path(p).resolve() for p in sys.argv[1:5])
    root.mkdir(parents=True, exist_ok=True)
    if shutil.disk_usage(root).free < 50*GIB:
        raise SystemExit("BLOCKED: at least 50 GiB free workspace required")
    failures = []
    for name, fn in (("WIM", wim_case), ("UDF", udf_case)):
        try:
            fn(exe, root / name, plugin, seed)
        except Exception:
            traceback.print_exc()
            failures.append(name)
        finally:
            case = root / name
            if case.is_dir():
                for item in case.iterdir():
                    if item.name != "host":
                        if item.is_dir():
                            shutil.rmtree(item)
                        else:
                            item.unlink()
    if failures:
        raise SystemExit("FAIL/BLOCKED: " + ", ".join(failures))
    print("PASS: actual TC large WIM and UDF acceptance. Cancellation not covered.", flush=True)
