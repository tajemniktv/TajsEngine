"""Compare unmodified builds on a pinned model. Includes CLI startup and close."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe", type=Path)
parser.add_argument("node", type=Path)
parser.add_argument("work", type=Path)
args = parser.parse_args()
assert hashlib.sha256(args.node.read_bytes()).hexdigest() == "81eec3b14b8ed25068448ffdc824528d03f1e844b20e017f5c3aab3f076b1fb8"
folder = args.work.resolve()
folder.mkdir(parents=True)
project = folder / "Nodes.tproject"


def run(phase, *options):
    start = time.perf_counter()
    result = subprocess.run([args.exe.resolve(), "--project", project, *options], capture_output=True, timeout=600)
    if result.returncode:
        raise RuntimeError(result.stderr.decode(errors="replace")[-2000:])
    print(json.dumps({"phase": phase, "seconds": round(time.perf_counter()-start, 4)}), flush=True)
    return result.stdout.decode("utf-8").splitlines()


run("create", "--init-project", "Nodes")
run("import", "--import-asset", args.node.resolve(), "--managed-source")
for _ in range(3):
    rows = run("list", "--list-assets")
    assert len(rows) > 1000
files = [p for p in folder.rglob("*") if p.is_file()]
print(json.dumps({"files": len(files), "bytes": sum(p.stat().st_size for p in files), "rows": len(rows)-1}), flush=True)
materials = [r.split("\t")[0] for r in rows if "\tmaterial\t" in r.lower()]
if materials:
    for value in ("0.31", "0.61", "0.71"):
        run("one_edit", "--set-asset-property", materials[0], "roughness", value)
run("validate", "--validate-project")
