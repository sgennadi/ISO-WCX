#!/usr/bin/env python3
"""Independent xorriso partition-offset regression (CI only).

Use real xorriso metadata, not duplicated synthetic descriptor bytes.
Assert that absolute and partition-relative images both extract the
same content after F5, and that only the intended payload and mirrored
directory size fields changed. Dummy boot files are not bootable code.
"""
from __future__ import annotations

import hashlib
import pathlib
import struct
import sys
import tempfile

from test_xorriso_el_torito_iso import execute, extract, no_workspace_leak

B = 2048
BASE = 16


def mirrored(data: bytes, at: int) -> int:
    little = int.from_bytes(data[at:at+4], "little")
    big = int.from_bytes(data[at+4:at+8], "big")
    assert little == big, ("mismatched both-endian field", at)
    return little


def descriptors(data: bytes, base: int) -> list[tuple[int, int]]:
    result = []
    for lba in range(base+16, base+32):
        at = lba*B
        assert data[at+1:at+7] == b"CD001\x01", ("descriptor", lba)
        kind = data[at]
        if kind == 255:
            return result
        if kind == 1 or (kind == 2 and data[at+88:at+91] in
                         (b"%/@", b"%/C", b"%/E")):
            result.append((base, lba))
    raise AssertionError("missing descriptor terminator")


def target_records(data: bytes, marker: bytes) -> tuple[int, list[int]]:
    """Locate marker by data ownership in all four literal ISO views."""
    views = descriptors(data, 0) + descriptors(data, BASE)
    assert len(views) == 4, views
    fields = []
    physical = set()
    for base, vd_lba in views:
        vd = vd_lba*B
        blocks = mirrored(data, vd+80)
        end = (base+blocks)*B
        assert end <= len(data)
        root_at = (base+mirrored(data, vd+158))*B
        root_bytes = mirrored(data, vd+166)
        pending = [(root_at, root_bytes)]
        seen = set()
        matches = []
        while pending:
            start, length = pending.pop()
            assert start not in seen, ("aliased directory", start)
            seen.add(start)
            assert start+length <= end and length%B == 0
            p = start
            while p < start+length:
                n = data[p]
                if n == 0:
                    p = (p//B+1)*B
                    continue
                assert n >= 34 and p+n <= start+length and p%B+n <= B
                name = data[p+33:p+33+data[p+32]]
                pos = (base+mirrored(data, p+2))*B
                size = mirrored(data, p+10)
                assert pos+size <= end
                if name not in (b"\0", b"\1"):
                    if data[p+25]&2:
                        pending.append((pos, size))
                    elif size == len(marker) and data[pos:pos+size] == marker:
                        matches.append((pos, p+10))
                p += n
        assert len(matches) == 1, (base, vd_lba, matches)
        pos, field = matches[0]
        physical.add(pos)
        fields.append(field)
    assert len(physical) == 1 and len(set(fields)) == 4
    return physical.pop(), fields


def nested_parent_record(data: bytes, base: int, joliet: bool) -> tuple[int, int]:
    """Find one non-root dot-dot record in a real independent tree."""
    views = descriptors(data, base)
    vd = next(lba*B for _, lba in views
              if data[lba*B] == (2 if joliet else 1))
    root = (base+mirrored(data, vd+158))*B
    length = mirrored(data, vd+166)
    p = root
    while p < root+length:
        n = data[p]
        if not n:
            p = (p//B+1)*B
            continue
        name = data[p+33:p+33+data[p+32]]
        if data[p+25]&2 and name not in (b"\0", b"\1"):
            at = (base+mirrored(data, p+2))*B
            parent = at+data[at]
            assert data[parent+32:parent+34] == b"\x01\x01"
            print(f"base={base} Joliet={joliet} directory={at//B} "
                  f"dot-dot={base+mirrored(data, parent+2)} "
                  f"root={root//B}", flush=True)
            return parent, at
        p += n
    raise AssertionError("independent fixture lacks a nested directory")


def partition_image(data: bytes, destination: pathlib.Path) -> None:
    assert data[510:512] == b"\x55\xaa"
    matches = []
    for i in range(4):
        entry = 446+16*i
        start, count = struct.unpack_from("<II", data, entry+8)
        if data[entry+4] in (0x17, 0x83, 0xcd) and start == BASE*4:
            matches.append((start, count))
    assert len(matches) == 1, matches
    start, count = matches[0]
    assert count and (start+count)*512 <= len(data)
    destination.write_bytes(data[start*512:(start+count)*512])


def dell_report_geometry(data: bytes) -> bytes:
    """Scale the reported T560 geometry without distributing Dell payloads.

    Preserve independently mastered directory/path tables and boot data.
    First PVD covers the appended ESP; first Joliet and both offset views
    end at the ISO/ESP boundary. Exactly 164 zero optical blocks follow
    the declared first PVD, as in the submitted structure report.
    This is a fixture transformation, NOT an ISO repair algorithm.
    """
    entries = [(data[446+16*i+4], *struct.unpack_from(
                "<II", data, 446+16*i+8)) for i in range(4)]
    iso, = [(t, s, n) for t, s, n in entries if t == 0xcd]
    esp, = [(t, s, n) for t, s, n in entries if t == 0xef]
    assert iso[1] == BASE*4 and iso[1]+iso[2] == esp[1]
    assert esp[1]%4 == 0 and esp[2]%4 == 0
    iso_end = esp[1]//4
    esp_end = (esp[1]+esp[2])//4
    assert esp_end*B <= len(data)
    assert not any(data[esp_end*B:]), "unexpected data after independently mastered ESP"
    views = descriptors(data, 0) + descriptors(data, BASE)
    assert views == [(0,16),(0,18),(BASE,32),(BASE,33)], views
    assert data[17*B] == 0 and data[19*B] == 255 and data[34*B] == 255
    result = bytearray(data[:esp_end*B])
    result.extend(bytes(164*B))
    for base, lba in views:
        blocks = (esp_end if lba == 16 else iso_end)-base
        struct.pack_into("<I", result, lba*B+80, blocks)
        struct.pack_into(">I", result, lba*B+84, blocks)
        assert mirrored(result,lba*B+80) == blocks
    assert result[:16*B] == data[:16*B]
    assert result[iso_end*B:esp_end*B] == data[iso_end*B:esp_end*B]
    assert mirrored(result,16*B+80)-mirrored(result,18*B+80) == esp[2]//4
    assert len(result)//B-mirrored(result,16*B+80) == 164
    print("PASS: scaled Dell PVD/Joliet/partition ends and 164-sector zero trailer", flush=True)
    return bytes(result)


def path_table_growth(editor: str, xorriso: str, root: pathlib.Path) -> None:
    """Force real independent Joliet L/M tables to cross a block boundary.

    The destination parent is small. The table must relocate without
    changing existing directory locations or any old table bytes.
    """
    source=root/"table-growth-source"
    (source/"data").mkdir(parents=True)
    marker=b"payload through path table growth"
    (source/"data"/"unchanged.txt").write_bytes(marker)
    names=[f"d{i:02d}-"+"a"*26 for i in range(29)]
    for name in names:
        assert len(name)==30
        (source/name).mkdir()
    image=root/"table-growth.iso"
    execute(xorriso,"-as","mkisofs","-R","-J","-iso-level","3",
            "-partition_offset",str(BASE),"-iso_mbr_part_type","0x17",
            "-partition_cyl_align","off","-o",image,source)
    original=bytearray(image.read_bytes())
    original.extend(bytes(64*B))
    blocks=len(original)//B
    for i in range(4):
        entry=446+16*i
        if original[entry+4]==0x17:
            assert struct.unpack_from("<I",original,entry+8)[0]==BASE*4
            struct.pack_into("<I",original,entry+12,(blocks-BASE)*4)
        else:
            assert original[entry+4]==0
    views=descriptors(original,0)+descriptors(original,BASE)
    for base,lba in views:
        struct.pack_into("<I",original,lba*B+80,blocks-base)
        struct.pack_into(">I",original,lba*B+84,blocks-base)
    image.write_bytes(original)
    leaf="new-"+"b"*36
    logical="data/"+leaf
    joliet_views=[(base,lba) for base,lba in views if original[lba*B]==2]
    assert len(joliet_views)==2
    old_tables={}
    for base,lba in joliet_views:
        size=mirrored(original,lba*B+132)
        assert size<=B<size+8+len(leaf.encode("utf-16-be")),size
        for field,order in ((140,"little"),(148,"big")):
            at=(base+int.from_bytes(original[lba*B+field:lba*B+field+4],order))*B
            old_tables[base,lba,field]=(at,size)
    execute(editor,image,"mkdir",logical)
    grown=image.read_bytes()
    assert len(grown)==len(original) and grown[:16*B]==original[:16*B]
    assert target_records(grown,marker)[0]==target_records(original,marker)[0]
    new_tables={}
    for base,lba in joliet_views:
        size=mirrored(grown,lba*B+132)
        assert B<size<=2*B
        for field,order in ((140,"little"),(148,"big")):
            old_at,old_size=old_tables[base,lba,field]
            at=(base+int.from_bytes(grown[lba*B+field:lba*B+field+4],order))*B
            assert at!=old_at and grown[old_at:old_at+B]==original[old_at:old_at+B]
            new_tables[base,lba,field]=at
    partition=root/"table-growth-partition.iso"
    partition_image(grown,partition)
    for index,view in enumerate((image,partition)):
        out=root/f"table-grown-{index}"
        execute(xorriso,"-osirrox","on","-indev",view,"-extract","/"+logical,out)
        assert out.is_dir() and not list(out.iterdir())
        assert extract(xorriso,view,"data/unchanged.txt",root)==marker
    # Shrinking the table across the same boundary must preserve the
    # retired second sector and the relocated table's physical start.
    execute(editor,image,"delete",logical)
    shrunk=image.read_bytes()
    assert len(shrunk)==len(grown) and shrunk[:16*B]==grown[:16*B]
    for base,lba in joliet_views:
        assert mirrored(shrunk,lba*B+132)==old_tables[base,lba,140][1]
        for field,order in ((140,"little"),(148,"big")):
            at=(base+int.from_bytes(shrunk[lba*B+field:lba*B+field+4],order))*B
            assert at==new_tables[base,lba,field]
            assert shrunk[at+B:at+2*B]==grown[at+B:at+2*B]
    partition_image(shrunk,partition)
    for index,view in enumerate((image,partition)):
        assert extract(xorriso,view,"data/unchanged.txt",root)==marker
        out=root/f"table-removed-{index}"
        execute(xorriso,"-osirrox","on","-indev",view,"-extract","/"+logical,out,
                expect_success=False)
        assert not out.exists()
    no_workspace_leak(root)
    print("PASS: partition-offset path table growth and shrink",flush=True)


def directory_growth(editor: str, xorriso: str, root: pathlib.Path) -> None:
    """Real RRIP/Joliet nested directory with an existing child.

    Grow its allocation using one F5 batch. Verify both namespaces,
    literal path-table relocation references and surviving child paths.
    """
    source=root/"directory-growth-source"
    (source/"data"/"child").mkdir(parents=True)
    marker=b"surviving nested payload"
    child_marker=b"surviving child payload"
    (source/"data"/"original.txt").write_bytes(marker)
    (source/"data"/"child"/"keep.txt").write_bytes(child_marker)
    image=root/"directory-growth.iso"
    execute(xorriso,"-as","mkisofs","-R","-J","-iso-level","3",
            "-partition_offset",str(BASE),"-iso_mbr_part_type","0x17",
            "-partition_cyl_align","off","-o",image,source)
    original=bytearray(image.read_bytes())
    original.extend(bytes(128*B))
    blocks=len(original)//B
    for i in range(4):
        entry=446+16*i
        if original[entry+4]==0x17:
            assert struct.unpack_from("<I",original,entry+8)[0]==BASE*4
            struct.pack_into("<I",original,entry+12,(blocks-BASE)*4)
        else:
            assert original[entry+4]==0
    views=descriptors(original,0)+descriptors(original,BASE)
    for base,lba in views:
        struct.pack_into("<I",original,lba*B+80,blocks-base)
        struct.pack_into(">I",original,lba*B+84,blocks-base)
    image.write_bytes(original)
    def parent_locations(data):
        locations=[]
        for base,lba in views:
            at=(base+mirrored(data,lba*B+158))*B
            end=at+mirrored(data,lba*B+166)
            found=[]
            while at<end:
                n=data[at]
                if not n:
                    at=(at//B+1)*B
                    continue
                ident=data[at+33:at+33+data[at+32]]
                if data[at+25]&2 and ident not in (bytes((0,)),bytes((1,))):
                    found.append(((base+mirrored(data,at+2))*B,mirrored(data,at+10)))
                at+=n
            assert len(found)==1,found
            locations.append(found[0])
        return locations
    old=parent_locations(original)
    assert all(size==B for _,size in old)
    incoming=root/"directory-growth-input"
    incoming.write_bytes(b"new nested file")
    names=["data/"+f"item-{i:02d}-"+"x"*40+".txt" for i in range(24)]
    args=[part for name in names for part in ("add",name,incoming)]
    execute(editor,image,"batch",*args)
    grown=image.read_bytes()
    assert len(grown)==len(original) and grown[:16*B]==original[:16*B]
    for (old_at,old_size),(new_at,new_size) in zip(old,parent_locations(grown)):
        assert new_at!=old_at and new_size>old_size
        assert grown[old_at:old_at+old_size]==original[old_at:old_at+old_size]
    for payload in (marker,child_marker):
        assert target_records(grown,payload)[0]==target_records(original,payload)[0]
    partition=root/"directory-growth-partition.iso"
    partition_image(grown,partition)
    for view in (image,partition):
        assert extract(xorriso,view,"data/original.txt",root)==marker
        assert extract(xorriso,view,"data/child/keep.txt",root)==child_marker
        for name in (names[0],names[-1]):
            assert extract(xorriso,view,name,root)==incoming.read_bytes()
    no_workspace_leak(root)
    print("PASS: partition-offset directory allocation growth",flush=True)


def large_physical_growth(editor: str,xorriso: str,root: pathlib.Path,
                          image: pathlib.Path,original: bytes,
                          appended: bool) -> None:
    """Prove F5 beyond the old 256 MiB quota without large Python buffers."""
    image.write_bytes(original)
    incoming=root/"large-growth-source.bin"
    name="data/beyond-old-quota.bin"
    with incoming.open("wb") as stream:
        stream.write(b"large growth head")
        stream.seek(272*1024*1024+12)
        stream.write(b"large growth tail")
    with incoming.open("rb") as stream:
        digest=hashlib.file_digest(stream,"sha256").digest()
    iso_slot,= [446+16*i for i in range(4)
                if original[446+16*i+4] in (0x17,0x83,0xcd)]
    iso_start,iso_count=struct.unpack_from("<II",original,iso_slot+8)
    boundary=(iso_start+iso_count)*512
    if appended:
        # A cancellation after the outer stage has grown must leave all
        # original bytes and the entire hidden EFI partition untouched.
        result=execute(editor,image,"batchcancelstaged","add",name,incoming,
                       expect_success=False)
        assert result.returncode==3,(result.stdout,result.stderr)
        assert image.read_bytes()==original
        no_workspace_leak(root)
    execute(editor,image,"add",name,incoming)
    shift=image.stat().st_size-len(original)
    assert shift>256*1024*1024 and shift%B==0,shift
    with image.open("rb") as stream:
        prefix=stream.read(35*B)
        assert struct.unpack_from("<I",prefix,iso_slot+12)[0]==iso_count+shift//512
        for base,lba in descriptors(original,0)+descriptors(original,BASE):
            assert mirrored(prefix,lba*B+80)==mirrored(original,lba*B+80)+shift//B
        if appended:
            stream.seek(boundary+shift)
            assert stream.read()==original[boundary:]
    out=root/"large-growth-readback.bin"
    execute(xorriso,"-osirrox","on","-indev",image,"-extract","/"+name,out)
    assert out.stat().st_size==incoming.stat().st_size
    with out.open("rb") as stream:
        assert hashlib.file_digest(stream,"sha256").digest()==digest
    out.unlink();incoming.unlink()
    image.write_bytes(original)
    no_workspace_leak(root)
    print("PASS: "+("appended ESP" if appended else "terminal ISO")+
          " growth beyond 256 MiB with independent streamed SHA-256 readback",flush=True)


def terminal_partition_growth(editor: str,xorriso: str,root: pathlib.Path) -> None:
    """Force physical growth of an independently mastered terminal ISO.

    Normalize only the fixture's MBR CHS and four declared ends to the
    explicitly supported profile. Never move an independent partition.
    """
    source=root/"terminal-growth-source"
    (source/"data").mkdir(parents=True)
    marker=b"keep independent payload"
    (source/"data"/"keep.txt").write_bytes(marker)
    image=root/"terminal-growth.iso"
    execute(xorriso,"-as","mkisofs","-R","-J","-iso-level","3",
            "-partition_offset",str(BASE),"-iso_mbr_part_type","0x17",
            "-partition_cyl_align","off","-o",image,source)
    original=bytearray(image.read_bytes())
    assert not any(original[:440])
    blocks=len(original)//B
    def chs(lba):
        cylinder,remaining=divmod(lba,64*32)
        head,sector=divmod(remaining,32)
        return bytes((head,sector+1|((cylinder>>2)&0xc0),cylinder&255))
    slots=[446+16*i for i in range(4) if original[446+16*i+4]]
    assert len(slots)==1
    slot=slots[0]
    assert struct.unpack_from("<I",original,slot+8)[0]==64
    struct.pack_into("<I",original,slot+12,(blocks-BASE)*4)
    original[slot+1:slot+4]=chs(64)
    original[slot+5:slot+8]=chs(blocks*4-1)
    for base,lba in descriptors(original,0)+descriptors(original,BASE):
        struct.pack_into("<I",original,lba*B+80,blocks-base)
        struct.pack_into(">I",original,lba*B+84,blocks-base)
    image.write_bytes(original)
    incoming=root/"terminal-growth-input"
    payload=b"Z"*(len(original)+13)
    incoming.write_bytes(payload)
    execute(editor,image,"add","data/large.bin",incoming)
    grown=image.read_bytes()
    assert len(grown)>len(original) and len(grown)%B==0
    final_blocks=len(grown)//B
    assert struct.unpack_from("<I",grown,slot+12)[0]==(final_blocks-BASE)*4
    expected_mbr=bytearray(original[:512])
    expected_mbr[slot+5:slot+8]=chs(final_blocks*4-1)
    struct.pack_into("<I",expected_mbr,slot+12,(final_blocks-BASE)*4)
    assert grown[:512]==expected_mbr
    assert grown[512:16*B]==original[512:16*B]
    for base,lba in descriptors(grown,0)+descriptors(grown,BASE):
        assert mirrored(grown,lba*B+80)==final_blocks-base
    assert target_records(grown,marker)[0]==target_records(original,marker)[0]
    partition=root/"terminal-growth-partition.iso"
    partition_image(grown,partition)
    for view in (image,partition):
        assert extract(xorriso,view,"data/large.bin",root)==payload
        assert extract(xorriso,view,"data/keep.txt",root)==marker
    # Another edit must be able to use the newly extended geometry.
    incoming.write_bytes(payload+bytes(B)+b"second physical growth")
    execute(editor,image,"add","data/large.bin",incoming)
    again=image.read_bytes()
    assert len(again)>len(grown)
    assert target_records(again,marker)[0]==target_records(original,marker)[0]
    partition_image(again,partition)
    for view in (image,partition):
        assert extract(xorriso,view,"data/large.bin",root)==incoming.read_bytes()
        assert extract(xorriso,view,"data/keep.txt",root)==marker
    no_workspace_leak(root)
    print("PASS: terminal partition physical growth",flush=True)
    large_physical_growth(editor,xorriso,root,image,bytes(original),False)


def main(editor: str, xorriso: str) -> None:
    with tempfile.TemporaryDirectory(prefix="iso-wcx-real-offset-") as tmp:
        root = pathlib.Path(tmp)
        for mode, bootable, partition_type, appended in (
            ("data-only", False, 0x17, False),
            ("dual-boot", True, 0x17, False),
            ("dell-appended-esp", True, 0xcd, True),
        ):
            source = root/mode
            (source/"data").mkdir(parents=True)
            logical = "data/rr-file.txt"
            marker = b"original independent partition-offset payload"
            untouched = b"independent unchanged file"
            (source/logical).write_bytes(marker)
            (source/"data/unchanged.txt").write_bytes(untouched)
            (source/"data/README").write_bytes(b"extensionless Dell payload")
            (source/"data/firmware").write_bytes(b"extensionless second payload")
            # Long RR name exercises real mastering metadata.
            (source/"data"/("long-"+"x"*180+".txt")).write_bytes(b"long name")
            image = root/(mode+".iso")
            command = [
                xorriso, "-as", "mkisofs", "-R", "-J", "-iso-level", "3",
                "-partition_offset", str(BASE), "-iso_mbr_part_type", hex(partition_type),
                "-partition_cyl_align", "off", "-V", "OFFSET_TEST",
                "-o", str(image),
            ]
            if bootable:
                (source/"BOOT").mkdir()
                (source/"BOOT/BIOS.IMG").write_bytes(b"B"*4096)
                esp = root/"appended.esp" if appended else source/"BOOT/EFI.IMG"
                esp.write_bytes(b"E"*(20*1024*1024 if appended else 16384))
                if appended:
                    command += ["-append_partition", "2", "0xef", str(esp)]
                command += ["-b", "BOOT/BIOS.IMG", "-c", "BOOT/CATALOG.BIN",
                            "-no-emul-boot", "-boot-load-size", "4",
                            "-eltorito-alt-boot", "-e",
                            "--interval:appended_partition_2:all::" if appended else "BOOT/EFI.IMG",
                            "-no-emul-boot"]
            execute(*command, str(source))
            original = image.read_bytes()
            entries = [(original[446+16*i+4], *struct.unpack_from(
                        "<II", original, 446+16*i+8)) for i in range(4)]
            iso_entry, = [(t, s, n) for t, s, n in entries
                          if t == partition_type and s == BASE*4]
            if appended:
                esp_entry, = [(t, s, n) for t, s, n in entries if t == 0xef]
                assert iso_entry[1]+iso_entry[2] == esp_entry[1]
                assert original[esp_entry[1]*512:(esp_entry[1]+esp_entry[2])*512] == esp.read_bytes()
                original = dell_report_geometry(original)
                image.write_bytes(original)
                # Each corrupted geometry must refuse even equal-size F5,
                # preserving the entire original image and any EFI bytes.
                incoming = root/"invalid-geometry.bin"
                incoming.write_bytes(b"X"*len(marker))
                for lba, blocks in ((32, esp_entry[1]//4-BASE+1),
                                    (18, esp_entry[1]//4-1)):
                    invalid = bytearray(original)
                    struct.pack_into("<I", invalid, lba*B+80, blocks)
                    struct.pack_into(">I", invalid, lba*B+84, blocks)
                    image.write_bytes(invalid)
                    execute(editor, image, "add", logical, incoming, expect_success=False)
                    assert image.read_bytes() == invalid
                    no_workspace_leak(root)
                invalid = bytearray(original)
                invalid[-1] = 1
                image.write_bytes(invalid)
                execute(editor, image, "add", logical, incoming, expect_success=False)
                assert image.read_bytes() == invalid
                no_workspace_leak(root)
                image.write_bytes(original)
            partition = root/(mode+"-partition.iso")
            partition_image(original, partition)
            # Independently mastered ISO9660 includes NAME.;1 aliases
            # for extensionless files; prove this regression really exists.
            assert b"README.;1" in original
            at, fields = target_records(original, marker)
            assert extract(xorriso, image, logical, root) == marker
            assert extract(xorriso, partition, logical, root) == marker
            incoming = root/"incoming.bin"
            incoming.write_bytes(b"S"*len(marker))
            # A known Joliet self-parent quirk is not permission to accept
            # arbitrary pointers. Corrupt only one of the secondary
            # records to refer to the target file's data block.
            for base in (0, BASE):
                parent, directory = nested_parent_record(original, base, True)
                assert directory != at
                bad = bytearray(original)
                struct.pack_into("<I", bad, parent+2, at//B-base)
                struct.pack_into(">I", bad, parent+6, at//B-base)
                image.write_bytes(bad)
                execute(editor, image, "add", logical, incoming, expect_success=False)
                assert image.read_bytes() == bad
                no_workspace_leak(root)
                # Primary ISO9660/RRIP must still point at its actual
                # parent. Do not allow the Joliet exception in PVDs.
                parent, directory = nested_parent_record(original, base, False)
                bad = bytearray(original)
                struct.pack_into("<I", bad, parent+2, directory//B-base)
                struct.pack_into(">I", bad, parent+6, directory//B-base)
                image.write_bytes(bad)
                execute(editor, image, "add", logical, incoming, expect_success=False)
                assert image.read_bytes() == bad
                no_workspace_leak(root)
            image.write_bytes(original)
            current = marker
            # Same size, then bounded growth from the original content
            # into zero padding, then shrink. Never reuse a retired
            # nonzero tail for the growth case.
            for replacement in (b"S"*len(marker), b"G"*B, b"short"):
                before = image.read_bytes()
                assert target_records(before, current) == (at, fields)
                incoming.write_bytes(replacement)
                execute(editor, image, "add", logical, incoming)
                expected = bytearray(before)
                expected[at:at+len(replacement)] = replacement
                for field in fields:
                    struct.pack_into("<I", expected, field, len(replacement))
                    struct.pack_into(">I", expected, field+4, len(replacement))
                assert image.read_bytes() == expected, (
                    mode, "unplanned metadata or payload change")
                partition_image(expected, partition)
                for view in (image, partition):
                    assert extract(xorriso, view, logical, root) == replacement
                    assert extract(xorriso, view, "data/unchanged.txt", root) == untouched
                current = replacement
                no_workspace_leak(root)
            # Replacing a file with no extension must work as well;
            # the literal ISO identifier stays byte-for-byte unchanged.
            ext_at, ext_fields = target_records(image.read_bytes(),
                                                 b"extensionless Dell payload")
            before = image.read_bytes()
            replacement = b"R"*len(b"extensionless Dell payload")
            incoming.write_bytes(replacement)
            execute(editor, image, "add", "data/README", incoming)
            expected = bytearray(before)
            expected[ext_at:ext_at+len(replacement)] = replacement
            assert len(ext_fields)==4 and image.read_bytes()==expected
            partition_image(expected, partition)
            for view in (image, partition):
                assert extract(xorriso, view, "data/README", root)==replacement
                assert extract(xorriso, view, "data/firmware", root)==b"extensionless second payload"
            no_workspace_leak(root)
            if appended:
                # Dell's long firmware names can differ between Rock Ridge
                # and Joliet. Resolve by extent ownership rather than
                # equating filename spellings across different namespaces.
                long_path = "data/long-"+"x"*180+".txt"
                long_at, long_fields = target_records(image.read_bytes(), b"long name")
                before = image.read_bytes()
                replacement = b"new value"
                incoming.write_bytes(replacement)
                execute(editor, image, "add", long_path, incoming)
                expected = bytearray(before)
                expected[long_at:long_at+len(replacement)] = replacement
                assert len(long_fields) == 4 and len(replacement) == len(b"long name")
                assert image.read_bytes() == expected
                partition_image(expected, partition)
                for view in (image, partition):
                    assert extract(xorriso, view, long_path, root) == replacement
                    assert extract(xorriso, view, logical, root) == current
                no_workspace_leak(root)
            committed = image.read_bytes()
            incoming.write_bytes(b"X"*(len(committed)+1))
            blocked=bytearray(committed)
            blocked[0]=0xeb  # outside the no-bootstrap growth profiles
            image.write_bytes(blocked)
            execute(editor, image, "add", logical, incoming, expect_success=False)
            assert image.read_bytes() == blocked
            image.write_bytes(committed)
            if appended:
                # Force physical expansion before the independently
                # mastered hidden EFI partition. Test both F5 routes,
                # all four views and complete byte-preservation of ESP.
                old_esp=esp_entry[1]*512
                esp_bytes=esp_entry[2]*512
                for name in (logical,"data/large-new.bin"):
                    before=image.read_bytes()
                    entries=[(446+16*i,before[446+16*i+4],*struct.unpack_from(
                        "<II",before,446+16*i+8)) for i in range(4)]
                    iso_slot,_,iso_start,iso_count=next(e for e in entries if e[1]==0xcd)
                    esp_slot,_,esp_start,esp_count=next(e for e in entries if e[1]==0xef)
                    boundary=esp_start*512
                    payload=b"P"*(boundary+B+13)
                    incoming.write_bytes(payload)
                    execute(editor,image,"add",name,incoming)
                    grown=image.read_bytes()
                    shift=len(grown)-len(before)
                    assert shift>0 and shift%B==0
                    assert grown[boundary+shift:]==before[boundary:]
                    assert struct.unpack_from("<I",grown,esp_slot+8)[0]==esp_start+shift//512
                    assert struct.unpack_from("<I",grown,esp_slot+12)[0]==esp_count
                    assert struct.unpack_from("<I",grown,iso_slot+12)[0]==iso_count+shift//512
                    for base,lba in descriptors(before,0)+descriptors(before,BASE):
                        assert mirrored(grown,lba*B+80)==mirrored(before,lba*B+80)+shift//B
                    catalog=struct.unpack_from("<I",before,17*B+71)[0]*B
                    assert grown[catalog:catalog+B]!=before[catalog:catalog+B]
                    assert target_records(grown,payload)[0]<boundary+shift
                    partition_image(grown,partition)
                    for view in (image,partition):
                        assert extract(xorriso,view,name,root)==payload
                        assert extract(xorriso,view,"data/unchanged.txt",root)==untouched
                    no_workspace_leak(root)
                image.write_bytes(committed)
                print("PASS: appended ESP physical expansion, repeated F5 and full suffix preservation",flush=True)
                large_physical_growth(editor,xorriso,root,image,committed,True)
            # Unlink a regular file in each independently mastered layout,
            # including the scaled Dell ESP geometry. Keep its old bytes.
            deleted_at,deleted_fields=target_records(committed,current)
            execute(editor,image,"delete",logical)
            deleted=image.read_bytes()
            assert len(deleted)==len(committed) and deleted[:35*B]==committed[:35*B]
            assert deleted[deleted_at:deleted_at+len(current)]==current
            partition_image(deleted,partition)
            for view in (image,partition):
                assert extract(xorriso,view,logical,root) is None
                assert extract(xorriso,view,"data/unchanged.txt",root)==untouched
            if appended:
                esp_at=esp_entry[1]*512
                esp_bytes=esp_entry[2]*512
                assert deleted[esp_at:esp_at+esp_bytes]==committed[esp_at:esp_at+esp_bytes]
            no_workspace_leak(root)
            # Restore the independent fixture for the relocation/add tests.
            image.write_bytes(committed)
            if mode == "data-only":
                # Give the independently mastered data-only volume a
                # deterministic common zero tail; no partitions move.
                expanded = bytearray(committed)
                expanded.extend(bytes(16*B))
                blocks = len(expanded)//B
                for i in range(4):
                    entry=446+16*i
                    if expanded[entry+4] == partition_type:
                        assert struct.unpack_from("<I",expanded,entry+8)[0] == BASE*4
                        struct.pack_into("<I",expanded,entry+12,(blocks-BASE)*4)
                    else:
                        assert expanded[entry+4] == 0
                for base,lba in descriptors(expanded,0)+descriptors(expanded,BASE):
                    struct.pack_into("<I",expanded,lba*B+80,blocks-base)
                    struct.pack_into(">I",expanded,lba*B+84,blocks-base)
                image.write_bytes(expanded)
                old_at, fields = target_records(expanded,current)
                replacement = b"relocated payload "*(B//8)
                assert len(replacement)>B
                incoming.write_bytes(replacement)
                execute(editor,image,"add",logical,incoming)
                updated=image.read_bytes()
                new_at,new_fields=target_records(updated,replacement)
                assert new_at!=old_at and new_fields==fields
                expected=bytearray(expanded)
                expected[new_at:new_at+len(replacement)]=replacement
                for (base,_),field in zip(descriptors(expanded,0)+descriptors(expanded,BASE),fields):
                    struct.pack_into("<I",expected,field-8,new_at//B-base)
                    struct.pack_into(">I",expected,field-4,new_at//B-base)
                    struct.pack_into("<I",expected,field,len(replacement))
                    struct.pack_into(">I",expected,field+4,len(replacement))
                assert updated==expected
                partition_image(updated,partition)
                for view in (image,partition):
                    assert extract(xorriso,view,logical,root)==replacement
                    assert extract(xorriso,view,"data/unchanged.txt",root)==untouched
                no_workspace_leak(root)
                # Add both a nested and a root file to existing directories.
                # Each independent filesystem must retain the old payloads.
                for name,payload in (("data/new-file.txt",b"nested new file"),
                                     ("new-root.bin",b"root new file")):
                    incoming.write_bytes(payload)
                    before=image.read_bytes()
                    execute(editor,image,"add",name,incoming)
                    updated=image.read_bytes()
                    assert len(updated)==len(before)
                    assert updated[:35*B]==before[:35*B]
                    partition_image(updated,partition)
                    for view in (image,partition):
                        assert extract(xorriso,view,name,root)==payload
                        assert extract(xorriso,view,logical,root)==replacement
                        assert extract(xorriso,view,"data/unchanged.txt",root)==untouched
                    no_workspace_leak(root)
                for name in ("new-directory","data/new-nested"):
                    before=image.read_bytes()
                    execute(editor,image,"mkdir",name)
                    updated=image.read_bytes()
                    assert len(updated)==len(before) and updated[:16*B]==before[:16*B]
                    partition_image(updated,partition)
                    for view in (image,partition):
                        out=root/("directory-"+name.replace("/","-"))
                        if out.exists():
                            out.rmdir()
                        execute(xorriso,"-osirrox","on","-indev",view,
                                "-extract","/"+name,out)
                        assert out.is_dir() and not list(out.iterdir())
                        assert extract(xorriso,view,logical,root)==replacement
                        assert extract(xorriso,view,"data/unchanged.txt",root)==untouched
                    no_workspace_leak(root)
                for name in ("data/new-nested","new-directory"):
                    before=image.read_bytes()
                    execute(editor,image,"delete",name)
                    updated=image.read_bytes()
                    assert len(updated)==len(before) and updated[:16*B]==before[:16*B]
                    partition_image(updated,partition)
                    for view in (image,partition):
                        out=root/("removed-"+name.replace("/","-"))
                        execute(xorriso,"-osirrox","on","-indev",view,
                                "-extract","/"+name,out,expect_success=False)
                        assert not out.exists()
                        assert extract(xorriso,view,logical,root)==replacement
                        assert extract(xorriso,view,"data/unchanged.txt",root)==untouched
                    no_workspace_leak(root)
                # Repeated add/delete cycles after directory retirement
                # must preserve old nonzero data and use only the suffix.
                previous_at=None
                for index in range(2):
                    name=f"data/cycle-{index}.txt"
                    payload=f"independent retired payload {index}".encode()
                    incoming.write_bytes(payload)
                    before=image.read_bytes()
                    execute(editor,image,"add",name,incoming)
                    added=image.read_bytes()
                    at,_=target_records(added,payload)
                    if previous_at is not None:
                        assert at>=previous_at+B
                    assert not any(before[at:at+B])
                    partition_image(added,partition)
                    for view in (image,partition):
                        assert extract(xorriso,view,name,root)==payload
                        assert extract(xorriso,view,logical,root)==replacement
                    execute(editor,image,"delete",name)
                    retired=image.read_bytes()
                    assert retired[at:at+B]==added[at:at+B]
                    if previous_at is not None:
                        assert retired[previous_at:previous_at+B]==before[previous_at:previous_at+B]
                    previous_at=at
                    partition_image(retired,partition)
                    for view in (image,partition):
                        assert extract(xorriso,view,name,root) is None
                        assert extract(xorriso,view,"data/unchanged.txt",root)==untouched
                    no_workspace_leak(root)
        path_table_growth(editor,xorriso,root)
        directory_growth(editor,xorriso,root)
        terminal_partition_growth(editor,xorriso,root)
    print("PASS: independent xorriso MBR offset 16, RRIP/Joliet, four-view F5/F7/rmdir and rollback")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: test_partition_offset_xorriso.py <editor> <xorriso>")
    main(sys.argv[1], sys.argv[2])
