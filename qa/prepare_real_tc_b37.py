"""Prepare an unmodified official TC executable and verified QA plugin files.
Run only in the disposable CI workspace. Never install into the runner profile.
"""
import hashlib
from pathlib import Path
import sys
import zipfile

EXPECTED = "4818308897b2cf3c041b68d4976f3b11f11a43be979ad1beb92e6fca6b6668ee"

def verify_package(package, destination):
    assert hashlib.sha256(package.read_bytes()).hexdigest() == EXPECTED
    with zipfile.ZipFile(package) as z:
        assert z.testzip() is None
        sums = {}
        for line in z.read("SHA256SUMS.txt").decode("utf-8").splitlines():
            checksum, name = line.split("  ", 1)
            assert name not in sums
            sums[name] = checksum
        required = ("ISO-WCX.wcx", "ISO-WCX.wcx64",
                    "ISO-WCX-libwim-x86.dll", "ISO-WCX-libwim-x64.dll")
        destination.mkdir(exist_ok=False)
        for name in required:
            data = z.read(name)
            assert hashlib.sha256(data).hexdigest() == sums[name], name
            (destination / name).write_bytes(data)
            print(name, sums[name], flush=True)

if __name__ == "__main__":
    verify_package(*(Path(x).resolve() for x in sys.argv[1:3]))
