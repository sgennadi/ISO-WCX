# Independent FAT sector layout; the managed probe only wraps RAW into VHDX.
import pathlib
import sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "tests"))
from test_virtual_fat import build_disk
root = pathlib.Path(sys.argv[1])
for kind in ("fat16", "fat32"):
    build_disk(root / (kind + ".raw"), kind)
