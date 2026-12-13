"""Generate an optional D3D12 replay fixture in an x64 MSVC developer shell."""
import argparse
from hashlib import sha256
from pathlib import Path
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("godot", type=Path, help="Local TajsGodot tree, used read-only")
    parser.add_argument("output", type=Path, help="Scratch directory for generated files")
    args = parser.parse_args()
    godot = args.godot.resolve()
    out = args.output.resolve()
    out.mkdir(exist_ok=True, parents=True)
    lab = godot / "engine-tests/lab/tinybvh"
    vendor = godot / "thirdparty/tinybvh"
    glb = lab / "fixtures/godot_ball.glb"
    packer = lab / "pack_glb.py"
    inputs = [
        ("Godot Ball", glb.read_bytes(), "221df654de1ec1333dd0f871ef63d608498dd5dfdbd1a6be5adc0f45d609e649"),
        ("packer", packer.read_bytes().replace(b"\r\n", b"\n"), "feb3a815f33fab40f97593cf4cb07ee679b65763ef1afaf9bd4ea414a42856be"),
        ("TinyBVH 1.9.2", b"".join(p.read_bytes().replace(b"\r\n", b"\n") for p in sorted(vendor.glob("*.h"))),
         "5e708253c4f69599e5f44bfe58988fdd3514f582dfb8218c7a5fa0563adacc98"),
    ]
    for name, data, expected in inputs:
        digest = sha256(data).hexdigest()
        if digest != expected:
            raise SystemExit(f"{name} digest mismatch: {digest}")
        print(f"{name} sha256={digest}", flush=True)
    subprocess.run([sys.executable, "-B", packer, glb, "ball.raw"], cwd=out, check=True)
    source = Path(__file__).with_name("tiny_export.cpp").resolve()
    subprocess.run(["cl.exe", "/nologo", "/std:c++20", "/EHsc", "/O2", "/fp:precise",
                    f"/I{vendor}", source, "/Fe:tiny_export.exe"], cwd=out, check=True)
    subprocess.run([out / "tiny_export.exe"], cwd=out, check=True)
    print(f"$env:TAJS_CWBVH_FIXTURE = '{out / 'ball.cwbvh'}'")


if __name__ == "__main__":
    main()
