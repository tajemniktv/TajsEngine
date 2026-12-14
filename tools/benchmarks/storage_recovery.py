"""Compare validation after interrupted saves in fresh disposable projects."""
import argparse
import json
import os
from pathlib import Path
import sqlite3
import statistics
import subprocess
import sys
import tempfile
import time


def interrupt(project):
    if project.read_bytes()[:16] == b"SQLite format 3\0":
        db = sqlite3.connect(project)
        assert db.execute("pragma journal_mode=WAL").fetchone()[0] == "wal"
        db.executescript("pragma synchronous=FULL; pragma cache_size=2; begin immediate;"
                         "delete from assets; update project set descriptor='{}';"
                         "insert into objects values('incomplete',65536,zeroblob(65536));")
    else:
        directory = project.parent / ".tajs-native-transaction"
        directory.mkdir()
        relative = "Content/Scenes/Main.tscene"
        (directory / "journal").write_text(f'tajs_native_transaction 1\n"{relative}" "{relative}"\n', encoding="ascii", newline="\n")
        (project.parent / relative).rename(directory / "old-0")
        (project.parent / relative).write_bytes(b"partial")
    os._exit(73)


def measure(exe, project):
    def run(*options):
        return subprocess.check_output([exe, "--project", project, *options], timeout=60)

    run("--init-project", "Recovery")
    baseline = run("--list-assets")
    assert b"Main" in baseline
    timings = []
    for _ in range(5):
        child = subprocess.run([sys.executable, __file__, "--interrupt", project], timeout=30)
        assert child.returncode == 73
        start = time.perf_counter()
        run("--validate-project")
        timings.append(round((time.perf_counter()-start)*1000, 2))
        assert run("--list-assets") == baseline
    return dict(validate_ms=timings, median_ms=statistics.median(timings))


if __name__ == "__main__":
    if sys.argv[1:2] == ["--interrupt"]:
        interrupt(Path(sys.argv[2]))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("work", type=Path)
    parser.add_argument("exe", type=Path, nargs="+")
    args = parser.parse_args()
    for exe in args.exe:
        with tempfile.TemporaryDirectory(dir=args.work) as folder:
            print(json.dumps({"build": str(exe), **measure(exe.resolve(), Path(folder) / "Recovery.tproject")}), flush=True)
