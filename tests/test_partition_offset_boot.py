#!/usr/bin/env python3
"""CI-only real optical boot before and after partition-offset F5.

Build disposable GRUB boot images; use SeaBIOS and non-Secure-Boot OVMF.
No KVM, network, production firmware payload or shipping dependency.
"""
from __future__ import annotations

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
              "cat", "echo", "halt", "normal"]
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
         expected: bytes, root: pathlib.Path) -> None:
    serial = root/f"{stage}-{firmware}.serial"
    errors = root/f"{stage}-{firmware}.stderr"
    args = ["qemu-system-x86_64", "-machine", "q35,accel=tcg",
            "-m", "512", "-display", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-nic", "none",
            "-no-reboot", "-boot", "order=d,strict=on", "-cdrom", str(image)]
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


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: test_partition_offset_boot.py <editor> <xorriso>")
    main(sys.argv[1], sys.argv[2])
    main(sys.argv[1], sys.argv[2], appended=True)
