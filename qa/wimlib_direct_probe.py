"""Independent DISM validation and elapsed time for the direct DLL probe."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import time

GIB=1024**3
MIB=1024**2
SIZE=5*GIB+65536

def digest(path):
    h=hashlib.sha256()
    with path.open("rb") as f:
        while block:=f.read(4*MIB):
            h.update(block)
    return h.hexdigest()

def dism(*args):
    subprocess.run(["dism.exe","/English",*map(str,args)],check=True,timeout=900)

def main(exe,dll,root,*,wcx=False):
    root.mkdir(parents=True,exist_ok=False)
    assert shutil.disk_usage(root).free>=40*GIB
    one,two=(root/"one",root/"two")
    for p in (one,two):
        p.mkdir()
    (one/"HELLO.TXT").write_bytes(b"index1 untouched")
    (two/"HELLO.TXT").write_bytes(b"index2 untouched")
    big=two/"BIG.BIN"
    block=bytes(4*MIB)
    with big.open("wb") as f:
        for offset in range(0,SIZE,len(block)):
            marker=f"QA:{offset:016X}".encode()
            f.write((marker+block[len(marker):])[:min(len(block),SIZE-offset)])
    expected=digest(big)
    many=two/"MANY"
    many.mkdir()
    for n in range(12000):
        (many/f"{n:05}.txt").write_bytes(f"{n:08}".encode())
    (two/"ADS.TXT").write_bytes(b"main")
    (two/"ADS.TXT:qa").write_bytes(b"named stream")
    os.link(two/"ADS.TXT",two/"HARDLINK.TXT")
    (two/"READONLY.TXT").write_bytes(b"readonly")
    os.chmod(two/"READONLY.TXT",0o444)
    image=root/"fixture.wim"
    dism("/Capture-Image",f"/ImageFile:{image}",f"/CaptureDir:{one}",
         "/Name:One","/Compress:none","/CheckIntegrity")
    dism("/Append-Image",f"/ImageFile:{image}",f"/CaptureDir:{two}",
         "/Name:Two","/CheckIntegrity")
    assert image.stat().st_size>=SIZE
    print("WIM bytes",image.stat().st_size,flush=True)
    os.chmod(two/"READONLY.TXT",0o666)
    shutil.rmtree(one)
    shutil.rmtree(two)
    payload=root/"payload.txt"
    def verify(expected_payload, expected_second=None, expected_first=None):
        with tempfile.TemporaryDirectory(dir=root) as d:
            for idx in (1,2):
                dest=Path(d)/str(idx)
                dest.mkdir()
                dism("/Apply-Image",f"/ImageFile:{image}",f"/Index:{idx}",
                     f"/ApplyDir:{dest}","/CheckIntegrity")
                assert (dest/"HELLO.TXT").read_bytes()==(
                    b"index1 untouched" if idx==1 else b"index2 untouched")
                edit=dest/"EDIT.TXT"
                wanted=expected_first if idx==1 else expected_payload
                if wanted is None:
                    assert not edit.exists()
                else:
                    assert edit.read_bytes()==wanted
                second=dest/"EDIT2.TXT"
                if idx==1 or expected_second is None:
                    assert not second.exists()
                else:
                    assert second.read_bytes()==expected_second
                if idx==2:
                    assert (dest/"BIG.BIN").stat().st_size==SIZE
                    assert digest(dest/"BIG.BIN")==expected
                    assert len(list((dest/"MANY").iterdir()))==12000
                    for n in range(12000):
                        assert (dest/"MANY"/f"{n:05}.txt").read_bytes()==f"{n:08}".encode()
                    assert (dest/"ADS.TXT").read_bytes()==b"main"
                    assert (dest/"ADS.TXT:qa").read_bytes()==b"named stream"
                    assert (dest/"ADS.TXT").samefile(dest/"HARDLINK.TXT")
                    assert (dest/"READONLY.TXT").stat().st_file_attributes & 1
                    os.chmod(dest/"READONLY.TXT",0o666)
                else:
                    assert not (dest/"BIG.BIN").exists()
                shutil.rmtree(dest)
    # Prove the independent fixture's metadata before comparing the writer.
    verify(None)
    for action,data in (("add",b"direct-add"),("replace",b"direct-replace"),
                        ("cancel",b"cancelled"),("delete",None)):
        if data is not None:
            payload.write_bytes(data)
        before=digest(image) if action=="cancel" else None
        started=time.monotonic()
        subprocess.run([str(exe),str(root),str(dll),action],check=True,timeout=1200)
        print("MEASURE",action,round(time.monotonic()-started,3),flush=True)
        if action=="cancel":
            assert digest(image)==before,"cancellation changed WIM bytes"
            verify(b"direct-replace")
        else:
            verify(data)
        assert not list(root.glob(".iso-wcx-edit-*")),"stage left behind"
        print("PASS independent",action,flush=True)
    if wcx:
        for action,first,second in (
            ("batch-add",b"batch-first",b"batch-second"),
            ("batch-replace",b"replace-first",b"replace-second"),
            ("batch-delete",None,None),
        ):
            if first is not None:
                payload.write_bytes(first)
                (root/"payload2.txt").write_bytes(second)
            started=time.monotonic()
            subprocess.run([str(exe),str(root),str(dll),action],check=True,timeout=1200)
            print("MEASURE",action,round(time.monotonic()-started,3),flush=True)
            verify(first,second)
            assert not list(root.glob(".iso-wcx-edit-*"))
            print("PASS independent",action,flush=True)
        # Multi-index changes must be applied in one private transaction.
        # Index 1 and index 2 use the same relative path but different
        # contents; independently validate both after each operation.
        for action,first,second in (
            ("multi-add",b"index1 add",b"index2 add"),
            ("multi-replace",b"index1 replace",b"index2 replace"),
            ("multi-cancel",b"cancel first",b"cancel second"),
            ("multi-delete",None,None),
        ):
            if first is not None:
                payload.write_bytes(first)
                (root/"payload2.txt").write_bytes(second)
            before=digest(image) if action=="multi-cancel" else None
            started=time.monotonic()
            subprocess.run([str(exe),str(root),str(dll),action],check=True,timeout=1200)
            print("MEASURE",action,round(time.monotonic()-started,3),flush=True)
            if action=="multi-cancel":
                assert digest(image)==before,"multi-index cancellation changed WIM bytes"
                verify(b"index2 replace",expected_first=b"index1 replace")
            else:
                verify(second,expected_first=first)
            assert not list(root.glob(".iso-wcx-edit-*")),"multi-index stage left behind"
            print("PASS independent",action,flush=True)
        # Test fallback in a separate tiny fixture. Do not expose the real
        # library to modifications: temporarily rename the private QA copy.
        small=root/"fallback"
        small.mkdir()
        src=small/"capture"
        src.mkdir()
        (src/"HELLO.TXT").write_bytes(b"preserve fallback index")
        small_image=small/"fixture.wim"
        dism("/Capture-Image",f"/ImageFile:{small_image}",f"/CaptureDir:{src}",
             "/Name:One","/Compress:fast","/CheckIntegrity")
        dism("/Append-Image",f"/ImageFile:{small_image}",f"/CaptureDir:{src}",
             "/Name:Two","/CheckIntegrity")
        (small/"payload.txt").write_bytes(b"fallback")
        name="ISO-WCX-libwim-x86.dll" if dll.suffix.lower()==".wcx" else "ISO-WCX-libwim-x64.dll"
        runtime=dll.parent/name
        saved=runtime.with_suffix(".dll.qa-save")
        assert runtime.is_file() and not saved.exists()
        runtime.rename(saved)
        try:
            subprocess.run([str(exe),str(small),str(dll),"native-add"],check=True,timeout=300)
            # A tampered DLL is never loaded, and must not prevent native fallback.
            runtime.write_bytes(b"QA invalid non-executable DLL")
            subprocess.run([str(exe),str(small),str(dll),"native-delete"],check=True,timeout=300)
            dest=small/"applied"
            dest.mkdir()
            dism("/Apply-Image",f"/ImageFile:{small_image}","/Index:2",
                 f"/ApplyDir:{dest}")
            assert (dest/"HELLO.TXT").read_bytes()==b"preserve fallback index"
            assert not (dest/"EDIT.TXT").exists()
            assert not list(small.glob(".iso-wcx-edit-*"))
            print("PASS WCX missing/tampered DLL fallback",flush=True)
        finally:
            if runtime.exists():
                runtime.unlink()
            saved.rename(runtime)
    print("PASS direct DLL edit/replace/delete/cancel and native DISM readback",flush=True)

if __name__=="__main__":
    main(*(Path(p).resolve() for p in sys.argv[1:4]),wcx="--wcx" in sys.argv[4:])
