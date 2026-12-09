"""Paired benchmark of the actual x64 WCX API, not a Total Commander GUI test.
All copies and independent validation are outside the timed interval.
Compare engine modes of the same build, not historical Stable binaries.
"""
import ctypes as c
import json
import os
from pathlib import Path
import shutil
import statistics
import struct
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))
from test_iso_edit import fixture, both, iso_record, B
from wimlib_direct_probe import dism, digest, GIB, MIB

def run(*args, env=None):
    p = subprocess.run(list(map(str,args)), env=env, check=True,
                       capture_output=True, text=True, timeout=1800)
    return p.stdout.strip()

def timed(fn):
    t=time.perf_counter()
    result=fn()
    return time.perf_counter()-t,result

def comparison(samples, baseline, fast):
    a=statistics.median(samples[baseline])
    b=statistics.median(samples[fast])
    return {"samples_seconds":samples,"median_seconds":{baseline:a,fast:b},
            "speedup":a/b if b else None}

def write_pattern(path, size):
    chunk=bytes(MIB)
    with path.open("wb") as f:
        for at in range(0,size,MIB):
            marker=f"QA:{at:016X}".encode()
            f.write((marker+chunk[len(marker):])[:min(MIB,size-at)])

def iso_extract_hash(image, wanted):
    # Independent primary namespace parser, streaming large file contents.
    import hashlib
    with image.open("rb") as f:
        f.seek(16*B+156)
        root=f.read(34)
        lba,size=struct.unpack_from("<I",root,2)[0],struct.unpack_from("<I",root,10)[0]
        assert size<=8*MIB
        f.seek(lba*B)
        directory=f.read(size)
        at=0
        while at<len(directory):
            n=directory[at]
            if not n:
                at=(at//B+1)*B
                continue
            rec=directory[at:at+n]
            at+=n
            name=rec[33:33+rec[32]]
            if name!=wanted.encode()+b";1":
                continue
            assert not rec[25]&0x82
            start,length=struct.unpack_from("<I",rec,2)[0],struct.unpack_from("<I",rec,10)[0]
            f.seek(start*B)
            h=hashlib.sha256()
            left=length
            while left:
                data=f.read(min(left,4*MIB))
                assert data
                h.update(data)
                left-=len(data)
            return length,h.hexdigest()
    raise AssertionError("missing ISO entry "+wanted)

def iso_bench(root, plugin, runner):
    import hashlib
    root.mkdir()
    # A real 2 GiB file with a valid single physical extent, plus a
    # five-byte existing target. Avoid a merely empty padded ISO.
    raw=fixture()
    payload_lba=len(raw)//B
    payload_bytes=2*GIB
    record=iso_record(20,B,2,b"\0")+iso_record(20,B,2,b"\1")
    record+=iso_record(21,5,0,b"HELLO.TXT;1")
    record+=iso_record(payload_lba,payload_bytes,0,b"BIG.BIN;1")
    raw[20*B:21*B]=bytes(B)
    raw[20*B:20*B+len(record)]=record
    both(raw,16*B+80,payload_lba+payload_bytes//B)
    seed=root/"seed.iso"
    big=root/"big.bin"
    write_pattern(big,payload_bytes)
    with seed.open("wb") as out,big.open("rb") as source:
        out.write(raw)
        shutil.copyfileobj(source,out,4*MIB)
    expected=(payload_bytes,digest(big))
    big.unlink()
    # Independent expected exact-byte hash for the no-remaster route.
    raw[21*B:21*B+5]=b"RENEW"
    with seed.open("rb") as source:
        source.seek(len(raw))
        h=hashlib.sha256(raw)
        while data:=source.read(4*MIB): h.update(data)
    patched=h.hexdigest()
    incoming=root/"incoming"
    incoming.mkdir()
    (incoming/"HELLO.TXT").write_bytes(b"RENEW")
    samples={"rebuild":[],"extent_patch":[],"extent_patch_async":[]}
    # Rotate positions to reduce order bias.
    for order in (("rebuild","extent_patch","extent_patch_async"),
                  ("extent_patch","extent_patch_async","rebuild"),
                  ("extent_patch_async","rebuild","extent_patch")):
        for mode in order:
            image=root/"work.iso"
            shutil.copyfile(seed,image)
            env=os.environ.copy()
            env.pop("ISO_WCX_ISO_FORCE_REBUILD",None)
            # Explicit values preserve the paired comparison after the default changes.
            env["ISO_WCX_OPTICAL_ASYNC_VERIFY"]="1" if mode=="extent_patch_async" else "0"
            env["ISO_WCX_ISO_FORCE_BUFFERED_STAGE"]="1"
            if mode=="rebuild":env["ISO_WCX_ISO_FORCE_REBUILD"]="1"
            sec,rc=timed(lambda:run(runner,plugin,image,"pack",incoming,"HELLO.TXT",env=env))
            assert rc.splitlines()[-1]=="0",rc
            assert iso_extract_hash(image,"HELLO.TXT")==(
                5,hashlib.sha256(b"RENEW").hexdigest())
            assert iso_extract_hash(image,"BIG.BIN")==expected
            if mode in ("extent_patch","extent_patch_async"):
                assert image.stat().st_size==seed.stat().st_size and digest(image)==patched
            else:
                assert image.stat().st_size>seed.stat().st_size
            image.unlink()
            samples[mode].append(sec)
            print("BENCH ISO",mode,round(sec,3),flush=True)
    result=comparison(samples,"rebuild","extent_patch")
    result["fixture_bytes"]=seed.stat().st_size
    result["async_comparison"]=comparison(samples,"extent_patch","extent_patch_async")
    result["async_vs_rebuild"]=comparison(samples,"rebuild","extent_patch_async")
    result["storage_mode"]="forced buffered stage in all three modes"
    result["async_note"]="WCX async explicitly on or off for each mode; setup fallback remains possible."
    seed.unlink()
    return result

def wim_open_bench(plugin,image,expected_min):
    # Native 64-bit Python loads the real WCX exports. Close each panel
    # before the next one opens; cache must survive that lifecycle.
    class Open(c.Structure):
        _fields_=[("ArcName",c.c_wchar_p),("OpenMode",c.c_int),
            ("OpenResult",c.c_int),("CmtBuf",c.c_wchar_p),
            ("CmtBufSize",c.c_int),("CmtSize",c.c_int),("CmtState",c.c_int)]
    class Header(c.Structure):
        _fields_=[("ArcName",c.c_wchar*1024),("FileName",c.c_wchar*1024),
            ("Flags",c.c_int),("PackSize",c.c_uint),("PackSizeHigh",c.c_uint),
            ("UnpSize",c.c_uint),("UnpSizeHigh",c.c_uint),
            ("HostOS",c.c_int),("FileCRC",c.c_int),("FileTime",c.c_int),
            ("UnpVer",c.c_int),("Method",c.c_int),("FileAttr",c.c_int),
            ("CmtBuf",c.c_void_p),("CmtBufSize",c.c_int),("CmtSize",c.c_int),
            ("CmtState",c.c_int),("Reserved",c.c_char*1024)]
    dll=c.WinDLL(str(plugin))
    op=dll.OpenArchiveW;op.argtypes=[c.POINTER(Open)];op.restype=c.c_void_p
    rd=dll.ReadHeaderExW;rd.argtypes=[c.c_void_p,c.POINTER(Header)];rd.restype=c.c_int
    cl=dll.CloseArchive;cl.argtypes=[c.c_void_p];cl.restype=c.c_int
    process=dll.ProcessFileW
    process.argtypes=[c.c_void_p,c.c_int,c.c_wchar_p,c.c_wchar_p]
    process.restype=c.c_int
    samples=[]
    expected_names=None
    for i in range(4):
        args=Open(str(image),0,0,None,0,0,0)
        elapsed,h=timed(lambda:op(c.byref(args)))
        assert h and args.OpenResult==0, args.OpenResult
        try:
            names=[]
            header=Header()
            while True:
                rc=rd(h,c.byref(header))
                if rc==10:break
                assert rc==0,rc
                names.append(header.FileName)
                # WCX ReadHeaderExW only describes the current entry;
                # ProcessFileW(PK_SKIP=0) advances the host cursor.
                assert process(h,0,None,None)==0
                assert len(names)<=1_000_000,"WCX listing exceeded safety bound"
            assert len(names)>=expected_min,len(names)
            if expected_names is None:expected_names=names
            else:assert names==expected_names
        finally:
            assert cl(h)==0
        samples.append(elapsed)
        print("BENCH WIM OPEN",i,round(elapsed,3),flush=True)
    return {"cold_process_seconds":samples[0],
            "repeat_seconds":samples[1:],
            "repeat_median_seconds":statistics.median(samples[1:]),
            "speedup_vs_first_open":samples[0]/statistics.median(samples[1:]),
            "entries":len(expected_names),
            "note":"Process cold open, then three repeated opens; OS disk cache not flushed."}

def wim_bench(root, plugin, driver, save_edit_result):
    root.mkdir()
    assert shutil.disk_usage(root).free>=40*GIB
    one,two=root/"one",root/"two"
    one.mkdir();two.mkdir()
    (one/"HELLO.TXT").write_bytes(b"index one")
    (two/"HELLO.TXT").write_bytes(b"index two")
    big=two/"BIG.BIN"
    write_pattern(big,5*GIB+65536)
    expected_big=digest(big)
    many=two/"MANY";many.mkdir()
    for i in range(12000):
        (many/f"{i:05}.txt").write_bytes(f"{i:08}".encode())
    seed=root/"seed.wim"
    dism("/Capture-Image",f"/ImageFile:{seed}",f"/CaptureDir:{one}",
         "/Name:One","/Compress:none","/CheckIntegrity")
    dism("/Append-Image",f"/ImageFile:{seed}",f"/CaptureDir:{two}",
         "/Name:Two","/CheckIntegrity")
    assert seed.stat().st_size>=5*GIB
    shutil.rmtree(one);shutil.rmtree(two)
    (root/"payload.txt").write_bytes(b"bench replacement")
    runtime=plugin.parent/"ISO-WCX-libwim-x64.dll"
    saved=runtime.with_suffix(".dll.bench-save")
    samples={"native":[],"direct":[]}
    image=root/"fixture.wim"
    for order in (("native","direct"),("direct","native"),("native","direct")):
        for mode in order:
            shutil.copyfile(seed,image)
            try:
                if mode=="native":runtime.rename(saved)
                sec,log=timed(lambda:run(driver,root,plugin,"native-add" if mode=="native" else "add"))
                assert "PASS WCX direct/fallback dispatch" in log,log
            finally:
                if saved.exists():saved.rename(runtime)
            for idx in (1,2):
                dest=root/"applied";dest.mkdir()
                dism("/Apply-Image",f"/ImageFile:{image}",f"/Index:{idx}",
                     f"/ApplyDir:{dest}","/CheckIntegrity")
                assert (dest/"HELLO.TXT").read_bytes()==(b"index one" if idx==1 else b"index two")
                if idx==1:
                    assert not (dest/"EDIT.TXT").exists()
                else:
                    assert (dest/"EDIT.TXT").read_bytes()==b"bench replacement"
                    assert digest(dest/"BIG.BIN")==expected_big
                    assert len(list((dest/"MANY").iterdir()))==12000
                    for i in range(12000):
                        assert (dest/"MANY"/f"{i:05}.txt").read_bytes()==f"{i:08}".encode()
                shutil.rmtree(dest)
            image.unlink()
            samples[mode].append(sec)
            print("BENCH WIM",mode,round(sec,3),flush=True)
    result=comparison(samples,"native","direct")
    result["fixture_bytes"]=seed.stat().st_size
    # The last benchmark is in-process and must not hold a DLL lock while
    # the missing-DLL comparison renames its private runtime file.
    save_edit_result(result)
    result["opening"]=wim_open_bench(plugin,seed,12000)
    return result

def main(plugin,iso_runner,wim_driver,root,output):
    root.mkdir()
    result={"scope":"actual x64 WCX exports on one runner; not TC GUI",
            "method":"ISO: three rotated trials per mode; WIM: three alternating pairs; pristine copies; independent validation outside timing",
            "limitations":"Synthetic fixtures, uncontrolled OS filesystem cache; same RC fallback, not older stable."}
    try:
        result["iso"]=iso_bench(root/"iso",plugin,iso_runner)
        output.write_text(json.dumps(result,indent=2),encoding="utf-8")
        def save_wim_edits(measured):
            result["wim"]=measured
            output.write_text(json.dumps(result,indent=2),encoding="utf-8")
        result["wim"]=wim_bench(root/"wim",plugin,wim_driver,save_wim_edits)
        output.write_text(json.dumps(result,indent=2),encoding="utf-8")
        print(json.dumps(result,indent=2),flush=True)
    finally:
        shutil.rmtree(root,ignore_errors=True)
if __name__=="__main__":
    main(*(Path(s).resolve() for s in sys.argv[1:6]))
