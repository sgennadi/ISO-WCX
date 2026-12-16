#!/usr/bin/env python3
"""CI-only real optical boot before and after partition-offset F5.

Build disposable GRUB boot images; use SeaBIOS and non-Secure-Boot OVMF.
No KVM, network, production firmware payload or shipping dependency.
"""
from __future__ import annotations

import hashlib
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

from test_partition_offset_xorriso import (
    B, BASE, target_records, partition_image, dell_report_geometry,
)
from test_xorriso_el_torito_iso import execute, extract, no_workspace_leak

BEGIN = b"ISO_WCX_PAYLOAD_BEGIN"
END = b"ISO_WCX_PAYLOAD_END"
CFG = """serial --unit=0 --speed=115200
terminal_output serial
search --no-floppy --label WCX_BOOT_TEST --set=root
echo ISO_WCX_PAYLOAD_BEGIN
cat /data/rr-file.txt
echo ISO_WCX_PAYLOAD_END
halt
"""


def make_boot_images(source: pathlib.Path, root: pathlib.Path, appended: bool) -> None:
    boot = source/"BOOT"
    boot.mkdir()
    cfg = root/"early.cfg"
    cfg.write_text(CFG, encoding="ascii")
    common = ["iso9660", "serial", "terminal", "search", "search_label",
              "cat", "echo", "halt", "normal", "part_msdos"]
    # The i386-pc-eltorito image format includes GRUB's CD bootstrap;
    # xorriso patches the boot information table in the mastered image.
    execute("grub-mkimage", "-O", "i386-pc-eltorito", "-p", "/boot/grub",
            "-c", cfg, "-o", boot/"BIOS.IMG", "biosdisk", *common)
    efi = root/"BOOTX64.EFI"
    execute("grub-mkimage", "-O", "x86_64-efi", "-p", "/boot/grub",
            "-c", cfg, "-o", efi, "part_gpt", "part_msdos", "fat", *common)
    esp = boot/"EFI.IMG"
    with esp.open("wb") as f:
        f.truncate((20 if appended else 16)*1024*1024)
    execute("mkfs.vfat", "-F", "16", esp)
    execute("mmd", "-i", esp, "::/EFI", "::/EFI/BOOT")
    execute("mcopy", "-i", esp, efi, "::/EFI/BOOT/BOOTX64.EFI")


def ovmf_pair() -> tuple[pathlib.Path, pathlib.Path]:
    for suffix in ("_4M", ""):
        code = pathlib.Path("/usr/share/OVMF")/f"OVMF_CODE{suffix}.fd"
        variables = pathlib.Path("/usr/share/OVMF")/f"OVMF_VARS{suffix}.fd"
        if code.is_file() and variables.is_file():
            return code, variables
    raise AssertionError("Non-Secure-Boot OVMF CODE/VARS pair missing")


def boot(image: pathlib.Path, firmware: str, stage: str,
         expected: bytes, root: pathlib.Path, disk: bool = False) -> None:
    serial = root/f"{stage}-{firmware}.serial"
    errors = root/f"{stage}-{firmware}.stderr"
    args = ["qemu-system-x86_64", "-machine", "q35,accel=tcg",
            "-m", "512", "-display", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-nic", "none",
            "-no-reboot"]
    if disk:
        # Snapshot mode keeps even firmware writes off the fixture.
        args += ["-snapshot", "-boot", "order=c,strict=on",
                 "-drive", f"if=ide,format=raw,file={image}"]
    else:
        args += ["-boot", "order=d,strict=on", "-cdrom", str(image)]
    if firmware == "UEFI":
        code, original_vars = ovmf_pair()
        variables = root/f"{stage}-OVMF_VARS.fd"
        shutil.copyfile(original_vars, variables)
        args += ["-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={code}",
                 "-drive", f"if=pflash,format=raw,unit=1,file={variables}"]
    actual = b""
    with errors.open("wb") as err:
        process = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=err)
        try:
            deadline = time.monotonic()+90
            while time.monotonic()<deadline:
                if serial.exists():
                    raw = serial.read_bytes()
                    actual = re.sub(rb"\x1b\[[0-?]*[ -/]*[@-~]", b"", raw)
                    actual = actual.replace(b"\r", b"")
                    framed = re.search(rb"(?:^|\n)"+BEGIN+rb"\n(.*?)\n"+END+
                                       rb"(?:\n|$)", actual, re.S)
                    if framed:
                        assert framed.group(1) == expected, (
                            stage, firmware, "wrong bootloader readback",
                            framed.group(1), expected)
                        print(f"PASS {firmware} {stage}: GRUB read {len(expected)} bytes",
                              flush=True)
                        return
                if process.poll() is not None:
                    break
                time.sleep(0.25)
            raise AssertionError((stage, firmware, "boot did not read expected payload",
                                  actual[-5000:], errors.read_bytes()[-2000:]))
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)


def main(editor: str, xorriso: str, appended: bool = False) -> None:
    with tempfile.TemporaryDirectory(prefix="iso-wcx-offset-boot-") as temp:
        root = pathlib.Path(temp)
        source = root/"source"
        (source/"data").mkdir(parents=True)
        logical = "data/rr-file.txt"
        marker = b"WCX_ORIGINAL_PAYLOAD_0123456789\n"
        (source/logical).write_bytes(marker)
        (source/"data/unchanged.txt").write_bytes(b"keep this file")
        make_boot_images(source, root, appended)
        image = root/"boot.iso"
        extra = []
        efi_path = "BOOT/EFI.IMG"
        if appended:
            esp = root/"appended.esp"
            (source/efi_path).rename(esp)
            extra = ["-append_partition", "2", "0xef", str(esp)]
            efi_path = "--interval:appended_partition_2:all::"
        execute(xorriso, "-as", "mkisofs", "-R", "-J", "-iso-level", "3",
                "-partition_offset", str(BASE), "-iso_mbr_part_type",
                "0xcd" if appended else "0x17",
                "-partition_cyl_align", "off", "-V", "WCX_BOOT_TEST",
                *extra, "-b", "BOOT/BIOS.IMG", "-c", "BOOT/CATALOG.BIN",
                "-no-emul-boot", "-boot-load-size", "4", "-boot-info-table",
                "-eltorito-alt-boot", "-e", efi_path, "-no-emul-boot",
                "-o", image, source)
        original = image.read_bytes()
        if appended:
            entries = [(original[446+16*i+4], *struct.unpack_from(
                        "<II", original, 446+16*i+8)) for i in range(4)]
            iso_entry, = [(t, s, n) for t, s, n in entries if t == 0xcd and s == BASE*4]
            esp_entry, = [(t, s, n) for t, s, n in entries if t == 0xef]
            assert iso_entry[1]+iso_entry[2] == esp_entry[1]
            assert original[esp_entry[1]*512:(esp_entry[1]+esp_entry[2])*512] == esp.read_bytes()
            original = dell_report_geometry(original)
            image.write_bytes(original)
        at, fields = target_records(original, marker)
        assert len(fields) == 4
        for firmware in ("BIOS", "UEFI"):
            boot(image, firmware, "original", marker, root)
        current = marker
        incoming = root/"incoming.txt"
        partition = root/"partition.iso"
        # Keep the serial payload on a single terminal line.
        replacements = (
            ("equal", b"E"*(len(marker)-1)+b"\n"),
            ("growth", b"WCX_GROWN_PAYLOAD_"+b"0123456789"*4+b"\n"),
            ("shrink", b"WCX_SHORT\n"),
        )
        for stage, replacement in replacements:
            before = image.read_bytes()
            assert target_records(before, current) == (at, fields)
            incoming.write_bytes(replacement)
            execute(editor, image, "add", logical, incoming)
            planned = bytearray(before)
            planned[at:at+len(replacement)] = replacement
            for field in fields:
                struct.pack_into("<I", planned, field, len(replacement))
                struct.pack_into(">I", planned, field+4, len(replacement))
            assert image.read_bytes() == planned, (stage, "unexpected changed bytes")
            partition_image(planned, partition)
            for view in (image, partition):
                assert extract(xorriso, view, logical, root) == replacement
                assert extract(xorriso, view, "data/unchanged.txt", root) == b"keep this file"
            for firmware in ("BIOS", "UEFI"):
                boot(image, firmware, stage, replacement, root)
            no_workspace_leak(root)
            current = replacement
        if appended:
            before=image.read_bytes()
            boundary=esp_entry[1]*512
            incoming.write_bytes(b"G"*(boundary+B+17))
            execute(editor,image,"add","data/growth.bin",incoming)
            grown=image.read_bytes()
            shift=len(grown)-len(before)
            assert shift>0 and grown[boundary+shift:]==before[boundary:]
            partition_image(grown,partition)
            for view in (image,partition):
                assert extract(xorriso,view,"data/growth.bin",root)==incoming.read_bytes()
                assert extract(xorriso,view,logical,root)==current
            for firmware in ("BIOS","UEFI"):
                boot(image,firmware,"appended-esp-relocated",current,root)
            no_workspace_leak(root)
    print("PASS: real SeaBIOS + OVMF optical boot before and after bounded F5")


def grub_mbr_reproduction(editor: str, xorriso: str, dell_chs: bool = False) -> None:
    """Known executable GRUB2 MBR: independent original/edited boots.

    The independently installed template must match the pinned profile.
    Negative fixtures retain the exact bytes on every refusal.
    """
    with tempfile.TemporaryDirectory(prefix="iso-wcx-grub-mbr-") as temp:
        root = pathlib.Path(temp)
        source = root/"source"
        (source/"data").mkdir(parents=True)
        marker = b"WCX_GRUB_DISK_BOOT\n"
        (source/"data/rr-file.txt").write_bytes(marker)
        if dell_chs:
            # More than one 178*32-sector cylinder before the ESP, so the
            # recorded CHS fields determine the nonstandard head count.
            (source/"data/padding.bin").write_bytes(b"P"*(4*1024*1024))
        make_boot_images(source, root, True)
        template = pathlib.Path("/usr/lib/grub/i386-pc/boot_hybrid.img")
        code = template.read_bytes()
        assert len(code) == 512 and any(code[:432])
        assert hashlib.sha256(code[:432]).hexdigest() == "fd0ea3596eddaf552456c8ee823e108c4bc16d1effbab9654626c3ed3cf62476", "GRUB package changed; review profile evidence"
        # The Dell report lists a copy of the bootstrap in the ISO tree.
        shutil.copyfile(template, source/"BOOT/BOOT_HYBRID.IMG")
        esp = root/"appended.esp"
        (source/"BOOT/EFI.IMG").rename(esp)
        image = root/"grub-hybrid.iso"
        execute(xorriso, "-as", "mkisofs", "-R", "-J", "-iso-level", "3",
                "-partition_offset", str(BASE), "-iso_mbr_part_type", "0xcd",
                "-partition_cyl_align", "off", "-V", "WCX_BOOT_TEST",
                "--grub2-mbr", template, "-append_partition", "2", "0xef", esp,
                "-b", "BOOT/BIOS.IMG", "-c", "BOOT/CATALOG.BIN",
                "-no-emul-boot", "-boot-load-size", "4", "-boot-info-table",
                "--grub2-boot-info", "-eltorito-alt-boot",
                "-e", "--interval:appended_partition_2:all::", "-no-emul-boot",
                "-o", image, source)
        raw = image.read_bytes()
        original = dell_report_geometry(raw)
        if dell_chs:
            image_bytes = bytearray(original)
            for slot in range(446,510,16):
                if image_bytes[slot+4] not in (0xcd,0xef):
                    continue
                start,count = struct.unpack_from("<II",image_bytes,slot+8)
                for offset,lba in ((1,start),(5,start+count-1)):
                    cylinder,rem=divmod(min(lba,1024*178*32-1),178*32)
                    head,sector=divmod(rem,32)
                    image_bytes[slot+offset:slot+offset+3]=bytes(
                        (head,(sector+1)|((cylinder>>2)&0xc0),cylinder&255))
            original=bytes(image_bytes)
        assert original[:440] == raw[:440], "Geometry normalization changed bootstrap"
        image.write_bytes(original)
        catalog = struct.unpack_from("<I", original, 17*B+71)[0]*B
        assert original[catalog+1] == 0 and original[catalog+32] == 0x88
        bios_lba = struct.unpack_from("<I", original, catalog+40)[0]
        pointer = struct.unpack_from("<Q", original, 0x1b0)[0]
        assert pointer == bios_lba*4+4
        assert struct.unpack_from("<Q", original, bios_lba*B+2548)[0] == bios_lba*4+5
        assert original[512:16*B] == bytes(16*B-512)
        print("GRUB template SHA256:", hashlib.sha256(code).hexdigest(), flush=True)
        print("GRUB mastered bootstrap 0..431 SHA256:",
              hashlib.sha256(original[:432]).hexdigest(), flush=True)
        print("GRUB master prefix matches template:", original[:432] == code[:432],
              "MBR pointer:", pointer, "BIOS LBA:", bios_lba, flush=True)
        report = execute(xorriso, "-indev", image, "-report_system_area", "plain",
                         "-report_el_torito", "plain")
        print(report.stdout, report.stderr, flush=True)
        boot(image, "BIOS", "grub-mbr-original-optical", marker, root)
        boot(image, "BIOS", "grub-mbr-original-disk", marker, root, disk=True)
        boot(image, "UEFI", "grub-mbr-original-optical", marker, root)
        boot(image, "UEFI", "grub-mbr-original-disk", marker, root, disk=True)
        assert image.read_bytes() == original
        incoming = root/"force-growth.bin"
        incoming.write_bytes(b"G"*(len(original)+B+17))
        # Unknown code and corrupted pointers must not become authorized
        # merely because other partition geometry is valid.
        diskboot = bios_lba*B+2048
        bad = []
        altered = bytearray(original); altered[100] ^= 1
        bad.append(("unknown-bootstrap", altered))
        altered = bytearray(original); struct.pack_into("<Q", altered, 432, pointer+1)
        bad.append(("wrong-mbr-pointer", altered))
        altered = bytearray(original); struct.pack_into("<Q", altered, diskboot+500, pointer+2)
        bad.append(("wrong-core-pointer", altered))
        altered = bytearray(original); struct.pack_into("<H", altered, diskboot+508, 65535)
        bad.append(("unbounded-core", altered))
        altered = bytearray(original); altered[diskboot+496] = 1
        bad.append(("extra-blocklist", altered))
        altered = bytearray(original); altered[2048] = 1
        bad.append(("unknown-system-area", altered))
        for label, altered in bad:
            image.write_bytes(altered)
            failure = execute(editor, image, "add", "data/large.bin", incoming,
                              expect_success=False)
            assert image.read_bytes() == altered, label
            no_workspace_leak(root)
            print("PASS GRUB2 refusal", label, failure.stderr[-500:], flush=True)
        if dell_chs:
            altered = bytearray(original)
            slot=next(s for s in range(446,510,16) if altered[s+4]==0xef)
            altered[slot+2] ^= 1
            image.write_bytes(altered)
            execute(editor,image,"add","data/large.bin",incoming,expect_success=False)
            assert image.read_bytes()==altered
            no_workspace_leak(root)
        image.write_bytes(original)
        esp_slot = next(446+16*i for i in range(4) if original[446+16*i+4]==0xef)
        boundary = struct.unpack_from("<I", original, esp_slot+8)[0]*512
        partition = root/"partition.iso"
        boot_size = (source/"BOOT/BIOS.IMG").stat().st_size
        boot_bytes = (boot_size+B-1)//B*B
        current = original
        for step in (1, 2):
            payload = bytes([65+step])*(len(current)+B+17)
            incoming.write_bytes(payload)
            execute(editor, image, "add", "data/large.bin", incoming)
            grown = image.read_bytes()
            shift = len(grown)-len(current)
            assert shift>0 and shift%B==0
            assert grown[:446] == current[:446]
            assert grown[512:16*B] == current[512:16*B]
            assert grown[bios_lba*B:bios_lba*B+boot_bytes] == current[bios_lba*B:bios_lba*B+boot_bytes]
            assert grown[boundary+shift:] == current[boundary:]
            assert struct.unpack_from("<I", grown, esp_slot+8)[0]*512 == boundary+shift
            if dell_chs:
                for slot in range(446,510,16):
                    if grown[slot+4] not in (0xcd,0xef):
                        continue
                    first,count=struct.unpack_from("<II",grown,slot+8)
                    for offset,lba in ((1,first),(5,first+count-1)):
                        cylinder,rem=divmod(min(lba,1024*178*32-1),178*32)
                        head,sector=divmod(rem,32)
                        assert grown[slot+offset:slot+offset+3]==bytes(
                            (head,(sector+1)|((cylinder>>2)&0xc0),cylinder&255))
            partition_image(grown,partition)
            for view in (image,partition):
                assert extract(xorriso,view,"data/large.bin",root)==payload
                assert extract(xorriso,view,"data/rr-file.txt",root)==marker
            for firmware in ("BIOS","UEFI"):
                for disk in (False,True):
                    boot(image,firmware,f"grub-growth-{step}-{'disk' if disk else 'cd'}",
                         marker,root,disk=disk)
            no_workspace_leak(root)
            current=grown
            boundary+=shift
        print("PASS: known GRUB2 MBR, two physical ESP relocations, full BIOS/suffix "
              "preservation, independent readback and optical/disk boots", flush=True)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: test_partition_offset_boot.py <editor> <xorriso>")
    main(sys.argv[1], sys.argv[2])
    main(sys.argv[1], sys.argv[2], appended=True)
    grub_mbr_reproduction(sys.argv[1], sys.argv[2])
    grub_mbr_reproduction(sys.argv[1], sys.argv[2], dell_chs=True)
