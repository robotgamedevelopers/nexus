"""Build the rollback reader from the local v1.0.80 Git object. No fetch."""
from pathlib import Path
import subprocess
import sys
import tempfile

pin = "6f6b54693ddc3c9c67b915225ff9129fefcf192d"
here = Path(__file__).resolve().parent
with tempfile.TemporaryDirectory() as tmp:
    store = Path(tmp) / "store"
    store.mkdir()
    for f in ("codec.cpp", "codec.h", "fs.h", "journal.cpp", "journal.h", "mem_fs.cpp",
              "posix_fs.cpp", "status.h", "store.cpp", "store.h"):
        (store / f).write_bytes(subprocess.check_output(["git", "show", f"{pin}:src/store/{f}"], cwd=here))
    subprocess.run([sys.argv[1], "-std=c++20", "-pthread", "-I", tmp, *sorted(store.glob("*.cpp")),
                    here / "morning_v1.cpp", "-o", sys.argv[2]], check=True)
