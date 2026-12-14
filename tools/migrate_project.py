"""Convert a closed loose project into a verified sibling, optionally switching in place."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import uuid
import time


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(root):
    files = {}
    folders = []
    for path in root.rglob("*"):
        if path.is_symlink() or path.is_junction():
            raise ValueError(f"Project contains a link: {path}")
        name = path.relative_to(root)
        if path.is_dir():
            folders.append(name)
        elif path.is_file():
            files[name] = digest(path)
        else:
            raise ValueError(path)
    return files, sorted(folders)


def migrate(engine, source, target, switch):
    source = source.resolve(strict=True)
    root = source.parent
    target = target.resolve()
    name = source.name
    if root == root.parent or root in target.parents or target == root or target.exists():
        raise ValueError("Choose a fresh destination outside the original project")
    if switch and target.parent != root.parent:
        raise ValueError("Switch requires a sibling staging directory")
    if list(root.glob("*.tproject")) != [source] or (root / ".tajs-native-transaction").exists() or (root / "Packs").exists():
        raise ValueError("Expected one closed, recovered loose project")
    contents = source.read_bytes()
    descriptor = json.loads(contents)
    mounts = [Path(mount) for mount in descriptor.get("content_roots", ["Content"])]
    original = inventory(root)
    files, folders = original
    documents = {p.as_posix(): h for p, h in files.items() if p.suffix.lower() in (".tasset", ".tscene")
                 and any(m in p.parents for m in mounts)}
    print(f"Inventory: {len(files)} files including {len(documents)} native documents", flush=True)
    target.mkdir(parents=True)
    for folder in folders:
        if folder.parts[0].lower() != "bulk" and not any(m in folder.parents for m in mounts):
            (target / folder).mkdir(exist_ok=True, parents=True)
    for path, expected in files.items():
        if path.as_posix() in documents or path == Path(name):
            continue
        if path.parts[0].lower() == "bulk" and path.suffix.lower() == ".bin" and path.stem == expected:
            continue
        dest = target / path
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(root / path, dest)
        if digest(dest) != expected:
            raise ValueError(f"Copy mismatch: {path}")
    catalog = target / name
    subprocess.run([engine, "--storage", "convert", source, catalog], check=True)
    subprocess.run([engine, "--storage", "verify", catalog], check=True)
    db = sqlite3.connect(catalog.as_uri() + "?mode=ro", uri=True)
    try:
        if db.execute("select descriptor from project").fetchone()[0].encode() != contents:
            raise ValueError("Descriptor was changed")
        if dict(db.execute("select path,manifest from assets")) != documents:
            raise ValueError("Asset digest or path mismatch")
        if db.execute("pragma integrity_check").fetchall() != [("ok",)]:
            raise ValueError("Catalog failed integrity check")
        count = db.execute("select count(*) from objects").fetchone()[0]
    finally:
        db.close()
    print(f"Verified {count} objects and exact original manifests", flush=True)
    if not switch:
        return catalog
    backup = root.with_name(root.name + ".loose-" + uuid.uuid4().hex[:12])
    record = backup.with_suffix(backup.suffix + ".json")
    with record.open("x", encoding="utf-8") as stream:
        json.dump({"original": str(root), "backup": str(backup), "candidate": str(target),
                   "sha256": {p.as_posix(): h for p, h in files.items()},
                   "directories": [p.as_posix() for p in folders]}, stream)
        stream.flush()
        os.fsync(stream.fileno())
    print(f"Recovery record: {record}", flush=True)
    return install(engine, root, target, backup, name, original)


def rename(source, destination):
    for attempt in range(10):
        try:
            source.rename(destination)
            return
        except PermissionError:
            if attempt == 9:
                raise
            time.sleep(0.5)


def install(engine, root, target, backup, name, original):
    if inventory(root) != original:
        raise ValueError("Project changed during conversion. Originals retained.")
    rename(root, backup)
    try:
        if inventory(backup) != original:
            raise ValueError("Backup verification failed")
        rename(target, root)
        try:
            subprocess.run([engine, "--storage", "verify", root / name], check=True)
        except BaseException:
            rename(root, target)
            raise
    except BaseException:
        if not root.exists():
            rename(backup, root)
        raise
    print(f"Original preserved at {backup}", flush=True)
    return root / name


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path)
    parser.add_argument("project", type=Path)
    parser.add_argument("--target", type=Path)
    parser.add_argument("--switch", action="store_true", help="Keep a verified original backup and install the new project")
    args = parser.parse_args()
    base = args.project.resolve().parent
    destination = args.target or base.with_name(base.name + ".packed-" + uuid.uuid4().hex[:12])
    print(migrate(args.engine.resolve(strict=True), args.project, destination, args.switch))
