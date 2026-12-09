"""Identify the checked-out source and visible working-tree changes for local validation."""
from __future__ import annotations

import hashlib
import os
from pathlib import Path
import subprocess


def git_bytes(root: Path, *args: str) -> bytes:
    # Git is selected by the local developer/CI environment; arguments are fixed
    # here, never supplied by an imported project or network request.
    return subprocess.check_output(["git", *args], cwd=root)


def capture_source_state(root: Path) -> dict:
    revision = git_bytes(root, "rev-parse", "HEAD").decode("ascii").strip()
    status = git_bytes(root, "status", "--porcelain=v1", "-z", "--untracked-files=all")
    diff = git_bytes(root, "diff", "--no-ext-diff", "--no-textconv", "--binary", "HEAD", "--")
    digest = hashlib.sha256()
    for data in (status, diff):
        digest.update(len(data).to_bytes(8, "little"))
        digest.update(data)
    paths = git_bytes(root, "ls-files", "--others", "--exclude-standard", "-z")
    for name in sorted(filter(None, paths.split(b"\0"))):
        path = root / os.fsdecode(name)
        digest.update(len(name).to_bytes(8, "little"))
        digest.update(name)
        if path.is_symlink():
            digest.update(b"L")
            digest.update(hashlib.sha256(os.fsencode(os.readlink(path))).digest())
            continue
        with path.open("rb") as stream:
            digest.update(b"F")
            digest.update(hashlib.file_digest(stream, "sha256").digest())
    if git_bytes(root, "rev-parse", "HEAD").decode("ascii").strip() != revision:
        raise ValueError("HEAD changed while capturing source metadata.")
    return {"revision": revision, "dirty": bool(status), "fingerprint": digest.hexdigest()}
