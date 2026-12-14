"""Read native documents in validation tools. Writes are for disposable test projects only."""
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile


def engine():
    if "--exe" in sys.argv:
        return sys.argv[sys.argv.index("--exe") + 1]
    if len(sys.argv) > 1 and sys.argv[1].lower().endswith(".exe"):
        return sys.argv[1]
    return Path(__file__).resolve().parents[2] / "cmake-build-clang-development" / "TajsEngine.exe"


def owner(path):
    if path.suffix.lower() == ".tproject":
        return path
    for folder in path.resolve().parents:
        if project := next(folder.glob("*.tproject"), None):
            return project
    raise FileNotFoundError(path)


def connect(project):
    return closing(sqlite3.connect(project.resolve().as_uri() + "?mode=ro", uri=True))


def read(path, exe=None):
    if path.suffix.lower() == ".tproject":
        with connect(path) as db:
            return db.execute("select descriptor from project").fetchone()[0].encode()
    if path.suffix.lower() not in (".tasset", ".tscene"):
        return path.read_bytes()
    return subprocess.check_output([exe or engine(), "--storage", "read", path], timeout=60)


def paths(folder, pattern="*", recursive=True):
    folder = folder.resolve()
    project = owner(folder / "_")
    with connect(project) as db:
        names = db.execute("select path from assets order by path").fetchall()
    for name, in names:
        path = project.parent / name
        if (path.is_relative_to(folder) if recursive else path.parent == folder) and path.match(pattern):
            yield path


def documents(project, exe=None):
    """Stream exact manifests from one snapshot without retaining the project in memory."""
    with subprocess.Popen([exe or engine(), "--storage", "documents", project], stdout=subprocess.PIPE) as process:
        try:
            while header := process.stdout.readline():
                path_size, size = map(int, header.split())
                path = project.parent / process.stdout.read(path_size).decode("utf-8")
                data = process.stdout.read(size)
                if len(data) != size:
                    raise ValueError(f"Incomplete document: {path}")
                yield path, json.loads(data)
            if process.wait():
                raise subprocess.CalledProcessError(process.returncode, process.args)
        finally:
            if process.poll() is None:
                process.terminate()


def object_bytes(project, digest, exe=None):
    return subprocess.check_output([exe or engine(), "--storage", "object", project, digest], timeout=90)


def seed(path, data):
    """Submit one detached fixture through the Development engine's normal validation."""
    with tempfile.TemporaryDirectory() as work:
        source = Path(work) / "fixture.json"
        source.write_bytes(data if isinstance(data, bytes) else data.encode())
        subprocess.run([engine(), "--storage", "fixture", owner(path), source, path], check=True, timeout=60)


def set_descriptor(project, descriptor):
    with closing(sqlite3.connect(project)) as db, db:
        db.execute("update project set descriptor=?,generation=generation+1", (json.dumps(descriptor),))


def simulate_loss(path):
    project = owner(path)
    with closing(sqlite3.connect(project)) as db, db:
        db.execute("pragma foreign_keys=on")
        deleted = db.execute("delete from assets where path=?", (path.relative_to(project.parent).as_posix(),))
        assert deleted.rowcount == 1
        db.execute("update project set generation=generation+1")
