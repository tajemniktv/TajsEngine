"""Kill an actual catalog writer with dirty pages and with a durable commit."""
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile


def child(project, commit):
    db = sqlite3.connect(project)
    assert db.execute("pragma journal_mode=WAL").fetchone()[0] == "wal"
    db.execute("pragma synchronous=FULL")
    db.execute("pragma cache_size=8")
    db.execute("pragma wal_autocheckpoint=0")
    db.execute("begin immediate")
    db.execute("update project set descriptor=json_set(descriptor,'$.name','Updated'),generation=generation+1")
    db.execute("update assets set path='Content/Edited.tscene',generation=generation+1")
    if commit:
        db.commit()
    else:
        db.execute("delete from assets")
        # Force dirty pages out of SQLite's private page cache.
        db.execute("insert into objects values('uncommitted',1048576,zeroblob(1048576))")
    os._exit(73)


def migration(exe, root, project):
    tool = Path(__file__).resolve().parents[2] / "tools" / "migrate_project.py"
    loose = root / "Original"
    scene = Path("Content/Scenes/Main.tscene")
    (loose / scene.parent).mkdir(parents=True)
    (loose / "Content/Empty").mkdir()
    (loose / "Sources").mkdir()
    (loose / "Sources/source.txt").write_bytes(b"Managed original")
    for path in (Path(project.name), scene):
        document = subprocess.check_output([exe, "--storage", "read", project.parent / path])
        (loose / path).write_bytes(document)
    before = {p.relative_to(loose): p.read_bytes() for p in loose.rglob("*") if p.is_file()}
    command = [sys.executable, tool, exe, loose / project.name, "--switch"]
    (loose / scene).write_bytes(b"broken")
    assert subprocess.run([*command, "--target", root / "Failed"]).returncode != 0
    assert (loose / scene).read_bytes() == b"broken"
    (loose / scene).write_bytes(before[scene])
    subprocess.run(command, check=True)
    backup, = (p for p in root.glob("Original.loose-*") if p.is_dir())
    assert before == {p.relative_to(backup): p.read_bytes() for p in backup.rglob("*") if p.is_file()}
    assert (loose / "Sources/source.txt").read_bytes() == b"Managed original"
    assert not (loose / scene).exists()
    assert subprocess.check_output([exe, "--storage", "read", loose / scene]) == before[scene]
    db = sqlite3.connect(loose / project.name)
    assert db.execute("select path from folders").fetchall() == [("Content/Empty",)]
    db.close()


def run(exe, root):
    root.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=root) as temp:
        project = Path(temp) / "Recovery.tproject"
        subprocess.run([exe, "--project", project, "--init-project", "Before"], check=True)
        migration(exe, Path(temp), project)
        orphan = project.parent / "Packs" / (hashlib.sha256(b"orphan").hexdigest() + ".pack")
        orphan.write_bytes(b"orphan")
        for mode, name, path in (("abort", "Before", "Content/Scenes/Main.tscene"),
                                 ("commit", "Updated", "Content/Edited.tscene")):
            child_result = subprocess.run([sys.executable, __file__, "--child", project, mode], timeout=15)
            assert child_result.returncode == 73
            assert Path(str(project) + "-wal").stat().st_size > 32
            subprocess.run([exe, "--storage", "verify", project], check=True)
            descriptor = json.loads(subprocess.check_output([exe, "--storage", "read", project]))
            scene = json.loads(subprocess.check_output([exe, "--storage", "read", project.parent / path]))
            assert descriptor["name"] == name and scene["id"] == descriptor["startup_scene"]
        subprocess.run([exe, "--storage", "compact", project], check=True)
        assert not orphan.exists()
        pack = next((project.parent / "Packs").glob("*.pack"))
        with pack.open("r+b") as stream:
            byte = stream.read(1)[0]
            stream.seek(0)
            stream.write(bytes([byte ^ 1]))
        assert subprocess.run([exe, "--storage", "verify", project]).returncode != 0
        assert subprocess.run([exe, "--storage", "compact", project]).returncode != 0
        assert pack.exists()


if __name__ == "__main__":
    if sys.argv[1] == "--child":
        child(sys.argv[2], sys.argv[3] == "commit")
    run(sys.argv[1], Path(sys.argv[2]))
