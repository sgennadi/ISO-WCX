"""Actual Total Commander VHDX editing, using the matched Native AOT WCX pair.

Run only on disposable GitHub-hosted interactive Windows machines. Each edit
starts with a fresh archive panel; never disguise a GUI/API failure as PASS.
The native independent reader checks the resulting namespace and file bytes.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys

import real_tc_host as h


def test_host_subdir_contract():
    # Pure harness regression: no TC process or WCX dispatch here. The real
    # GUI acceptance below remains mandatory. Like CleanHost in the INF
    # harness, this subclass must not preregister plugins via Host.__init__.
    class CleanStyleHost(h.Host):
        def __init__(self):
            pass

    clean = CleanStyleHost()
    assert "archive_subdir" not in vars(clean)
    assert clean.operation_subdir("iso") == ""
    assert clean.operation_subdir("wim") == "image2"
    normal = CleanStyleHost()
    normal.archive_subdir = "partition1"
    assert normal.operation_subdir("vhdx") == "partition1"
    assert clean.operation_subdir("iso") == ""
    print("PASS: host subdirectory contract (non-UI regression)", flush=True)


def last_entry(host, expected, enter=False):
    host.focus(2)
    hwnd = host.query(2)
    h.post(hwnd, 0x100, 0x23)  # End
    h.post(hwnd, 0x101, 0x23)
    h.wait_for("last entry caret", lambda: host.query(1008) == host.query(1002) - 1)
    observed = host.clipboard_name().strip("\\/").casefold()
    if observed != expected.casefold():
        raise RuntimeError(f"Wrong archive entry: {observed!r}, expected {expected!r}")
    if enter:
        h.post(hwnd, 0x100, 0x0D)
        h.post(hwnd, 0x101, 0x0D)


def wait_archive_path(host, image, relative):
    # TC may list metadata directories such as System Volume Information;
    # alphabetical ordering of folders is not proof of the active path.
    expected = (str(image) + "\\" + relative.replace("/", "\\") + "\\*.*").casefold()
    h.wait_for("actual TC archive path", lambda: any(
        h.text_of(control).replace("/", "\\").casefold() == expected
        for control in h.controls(host.main)), 30)
    print("Verified actual TC archive path:", expected, flush=True)


def enter_folder(host, name):
    host.select_file(2, name)
    hwnd = host.query(2)
    h.post(hwnd, 0x100, 0x0D)
    h.post(hwnd, 0x101, 0x0D)


def backup_names(image):
    return set(image.parent.glob(image.name + ".iso-wcx-*.backup.vhdx"))


def exercise(exe, root, plugin, verifier, fixture):
    root.mkdir()
    source = root / "source"
    source.mkdir()
    image = root / fixture.name
    shutil.copyfile(fixture, image)
    original = h.digest(fixture)
    operations = [
        ("add", "LABEDIT.TXT", b"actual TC Native AOT VHDX add", ""),
        ("add", "LABEDIT.TXT", b"replacement exact bytes: 0123456789", ""),
        ("mkdir", "LABDIR", None, ""),
        ("delete", "LABEDIT.TXT", None, ""),
    ]
    if fixture.stem == "ntfs-gpt":
        # Exact pre-existing Unicode leaf: replace and delete through the real
        # TC panels. Creation of a new Unicode leaf remains deliberately refused.
        operations += [
            ("add", "שלום-данные.txt",
             "actual TC Unicode replacement: שלום данные".encode("utf-8"), "Reports"),
            ("delete", "שלום-данные.txt", None, "Reports"),
        ]
    first_backup = None
    for number, (operation, name, data, subdir) in enumerate(operations, 1):
        payload = source / name
        before = root / f"before-{number}.vhdx"
        shutil.copyfile(image, before)
        prior_hash = h.digest(before)
        prior_backups = backup_names(image)
        if data is not None:
            payload.write_bytes(data)
        operation_subdir = "/".join(part for part in ("partition1", subdir) if part)
        host = h.Host(exe, root / f"host-{number}", plugin, source, image,
                      archive_subdir=operation_subdir)
        try:
            host.startup()
            last_entry(host, "partition1", enter=True)
            # Confirm the actual partition path, not just OpenArchive or
            # one particular folder's position in the host's sort order.
            wait_archive_path(host, image, "partition1")
            if subdir:
                enter_folder(host, subdir)
                wait_archive_path(host, image, operation_subdir)
            elif fixture.stem != "ntfs-gpt":
                host.select_file(2, "README.TXT")
            if operation == "add":
                host.select_file(1, name)
                host.act("cm_Copy", "pack", "copy")
            elif operation == "mkdir":
                host.focus(2)
                host.act("cm_MkDir", "mkdir", "folder", name)
            else:
                host.select_file(2, name)
                host.act("cm_Delete", "delete", "delete", name)
            host.save_evidence()
        except Exception:
            host.save_evidence()
            raise
        finally:
            host.stop()

        # Require a new retained backup with the exact pre-edit physical bytes,
        # which also distinguishes Native DLL dispatch from the old FAT writer.
        new_backups = backup_names(image) - prior_backups
        assert len(new_backups) == 1, new_backups
        backup = next(iter(new_backups))
        assert h.digest(backup) == prior_hash, "Incorrect backup bytes"
        assert h.digest(before) == prior_hash, "Reference changed"
        assert not list(image.parent.glob(image.name + ".iso-wcx-*.stage.vhdx"))
        if first_backup is None:
            first_backup = backup
        assert h.digest(first_backup) == original
        assert h.digest(fixture) == original

        guest = "/".join(part for part in ("partition1", subdir, name) if part)
        args = [str(verifier), "--verify-ui", str(before), str(image),
                operation, guest]
        if data is not None:
            args.append(str(payload))
        subprocess.run(args, check=True, timeout=90)
        print("PASS: actual TC", fixture.name, operation, name,
              "verified native readback and backup", flush=True)

    # Launch a fresh host for an actual post-delete re-open. Native
    # verification already checked exact final names and the written bytes.
    host = h.Host(exe, root / "final-reopen", plugin, source, image,
                  archive_subdir="partition1")
    try:
        host.startup()
        last_entry(host, "partition1", enter=True)
        wait_archive_path(host, image, "partition1")
        host.save_evidence()
    finally:
        host.stop()
    detail = " plus existing Unicode replace/delete" if fixture.stem == "ntfs-gpt" else ""
    print("PASS: real Total Commander F5 add/replace, F7 and Delete" + detail,
          fixture.name, flush=True)


if __name__ == "__main__":
    exe, root, plugin, verifier, fixtures = map(lambda s: Path(s).resolve(), sys.argv[1:6])
    runner = Path(os.environ["RUNNER_TEMP"]).resolve()
    assert os.environ.get("GITHUB_ACTIONS") == "true"
    assert root.is_relative_to(runner) and exe.is_relative_to(runner)
    assert (plugin / "DiscUtilsNative.dll").is_file()
    assert os.environ.get("TC_QA_VERSION"), "Exact WCX build identity required"
    test_host_subdir_contract()
    root.mkdir()
    print("Actual TC host SHA256:", h.digest(exe), flush=True)
    print("Native DLL SHA256:", h.digest(plugin / "DiscUtilsNative.dll"), flush=True)
    for name in ("fat16.vhdx", "fat32.vhdx", "ntfs-gpt.vhdx"):
        exercise(exe, root / Path(name).stem, plugin, verifier, fixtures / name)
    print("PASS: actual Total Commander VHDX Native AOT dispatch", flush=True)
