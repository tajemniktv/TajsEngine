"""Compile staged lighting and transport DXIL for Navi 10 with RGA. Requires msgpack.

Run after a Development build with rga and dxc on PATH. Pass --out a fresh directory.
Analyzes static pixel and compute ISA only. Achieved occupancy, bandwidth and divergence
need a separate hardware trace. Do not mix this run with benchmark timing.
"""
import argparse
import collections
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

import msgpack


# Mirror the bindless frame layout in frame_pipelines.cpp. RGA's generated
# signature uses descriptor tables in place of root constants and UAVs.
def signature(split, compute=False):
    pixel = "visibility=SHADER_VISIBILITY_PIXEL"
    params = ["RootFlags(ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED | SAMPLER_HEAP_DIRECTLY_INDEXED)",
              "CBV(b0)", f"DescriptorTable(SRV(t0),{pixel})", "RootConstants(num32BitConstants=16,b1)",
              *(f"DescriptorTable(SRV(t{i}),{pixel})" for i in range(1, 4)),
              "DescriptorTable(SRV(t116,numDescriptors=41))",
              "SRV(t0,space=2,visibility=SHADER_VISIBILITY_VERTEX)", f"RootConstants(num32BitConstants=1,b2,{pixel})"]
    if compute:
        params = params[:8] + ["DescriptorTable(UAV(u0))", "RootConstants(num32BitConstants=4,b2)", "UAV(u0,space=3)",
                               "UAV(u1)", "UAV(u2)", "UAV(u3)", "UAV(u4)", "RootConstants(num32BitConstants=2,b3)"]
        params[0] = params[0].replace("ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT | ", "")
        params = [param.replace("," + pixel, "") for param in params]
        pixel = "visibility=SHADER_VISIBILITY_ALL"
    elif split:
        params.append(f"UAV(u0,space=3,{pixel})")
    for slot, filt, address in [(0, "POINT", "CLAMP"), (10, "LINEAR", "WRAP")]:
        params.append(f"StaticSampler(s{slot},filter=FILTER_MIN_MAG_MIP_{filt},addressU=TEXTURE_ADDRESS_{address},"
                      f"addressV=TEXTURE_ADDRESS_CLAMP,addressW=TEXTURE_ADDRESS_CLAMP,maxAnisotropy=1,"
                      f"comparisonFunc=COMPARISON_ALWAYS,borderColor=STATIC_BORDER_COLOR_TRANSPARENT_BLACK,{pixel})")
    return '#define RS "' + ",".join(params) + '"\n'


def pipeline(inputs, lighting, fmt="R32G32B32A32_FLOAT"):
    # MeshVertex, InstanceData and previous position use three streams.
    offsets = [0, 0, 0]
    elements = []
    for name, index, mask, kind in re.findall(r"^; (\w+)\s+(\d+)\s+([xyzw]+)\s+\d+\s+NONE\s+(float|uint)\b",
                                              inputs.split("; Output signature:")[0], re.M):
        slot = 2 if (name, index) == ("POSITION", "1") else int(len(elements) >= 7)
        rate = "INSTANCE" if slot == 1 else "VERTEX"
        fmt = "".join(component + "32" for component in "RGBA"[:len(mask)])
        elements.append(f'{{ "{name}", {index}, DXGI_FORMAT_{fmt}_{kind.upper()}, {slot}, {offsets[slot]}, '
                        f'D3D12_INPUT_CLASSIFICATION_PER_{rate}_DATA, {int(slot == 1)} }}')
        offsets[slot] += 4 * len(mask)
    if inputs and (offsets != [72, 304, 12] or len(elements) != 29):
        raise ValueError(f"Unexpected ViewVertex layout: {offsets}")
    return "\n".join(["# schemaVersion", "1.0", "# InputLayoutNumElements", str(len(elements)), "# InputLayout",
                      *elements, "# PrimitiveTopologyType", "D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE",
                      "# NumRenderTargets", str(int(lighting)), "# RTVFormats",
                      "{" + f" DXGI_FORMAT_{fmt} " + "}" if lighting else "{ }", ""])


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def analyze(folder, compute):
    suffix = "comp" if compute else "pixel"
    # RGA DX12 may report wavefront size 0 and scratch N/A in CSV. Read
    # actual wave size and scratch enable from AMD PAL pipeline metadata.
    binary = (folder / "gfx1010_shader.bin").read_bytes()
    stream = msgpack.Unpacker(strict_map_key=False)
    stream.feed(binary[binary.index(b"\x82\xaeamdpal.version"):])
    stage = next(stream)["amdpal.pipelines"][0][".hardware_stages"][".cs" if compute else ".ps"]
    with (folder / f"gfx1010_stats_{suffix}.csv").open() as source:
        stats, = csv.DictReader(source)
    vgpr, sgpr, wave = (stage[key] for key in (".vgpr_count", ".sgpr_count", ".wavefront_size"))
    if wave not in (32, 64) or (vgpr, sgpr) != (int(stats["USED_VGPRs"]), int(stats["USED_SGPRs"])):
        raise ValueError("Inconsistent PAL and RGA shader statistics")
    # AMD RDNA Architecture, p.11. 1024 physical VGPRs per SIMD32.
    # This intentionally ignores allocation rounding and all other limits.
    limit = min(20, 1024 // (vgpr * (wave // 32)))
    isa = (folder / f"gfx1010_isa_{suffix}.txt").read_text()
    ops = collections.Counter(re.findall(r"^\s+(\w+)\b[^\n]*// [\da-fA-F]+:", isa, re.M))
    ops.pop("s_code_end", None)
    if not ops:
        raise ValueError("Empty ISA disassembly")
    return dict(vgpr=vgpr, sgpr=sgpr, wave=wave, vgpr_wave_ceiling=limit, scratch_enabled=stage[".scratch_en"],
                scratch_bytes=None if stats["SCRATCH_MEM"] == "N/A" else int(stats["SCRATCH_MEM"]),
                vgpr_spills=int(stats["VGPR_SPILLS"]), sgpr_spills=int(stats["SGPR_SPILLS"]),
                isa_bytes=int(stats["ISA_SIZE"]), static_instructions=sum(ops.values()),
                scalar_loads=sum(v for k, v in ops.items() if k.startswith(("s_buffer_load", "s_load"))),
                vector_loads=sum(v for k, v in ops.items() if k.startswith(("buffer_load", "global_load", "flat_load", "tbuffer_load"))),
                memory_opcodes={k: v for k, v in ops.items() if k.startswith(
                    ("buffer_", "image_", "s_buffer_", "s_load_", "scratch_", "global_", "flat_", "tbuffer_"))})


def publish_editor(results):
    # Keep raw RGA artifacts and machine-local command lines out of the editor.
    folder = Path(os.environ["LOCALAPPDATA"]) / "TajemnikTV/TajsEngine/Profiles"
    folder.mkdir(parents=True, exist_ok=True)
    target = folder / "lighting-gfx1010.json"
    shaders = {name + ".dxil": {k: v for k, v in metrics.items()
                                        if k not in ("command", "memory_opcodes")}
               for name, metrics in results.items()}
    with tempfile.NamedTemporaryFile(dir=folder, delete=False) as pending:
        path = Path(pending.name)
    try:
        path.write_text(json.dumps(dict(schema=2, target="gfx1010", shaders=shaders), indent=2), encoding="utf-8")
        path.replace(target)
    finally:
        path.unlink(missing_ok=True)
    print(f"Restart the editor to load {target}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--publish-editor", action="store_true",
                        help="Replace the per-user offline shader statistics after all selected shaders succeed")
    parser.add_argument("--assets", type=Path, default=Path("cmake-build-clang-development/assets"))
    parser.add_argument("--dxc", type=Path, default=shutil.which("dxc"))
    shaders = ("Shade-no-local-rays", "ShadeVisibility-no-local-rays", "ShadeVisibilityCompact",
               "ResolveOpaqueMaterial", "ShadeResolvedMaterial", "AmbientOcclusion", "ScreenReflections") + tuple(
        stem + suffix for stem in ("RayAmbientOcclusion", "RayTracedReflections", "VisibilityLocalShadowMask",
                                   "TraceReferenceOpaque", "TraceReferenceThin", "TraceReference", "TraceReferenceAllHits")
        for suffix in ("-compressed8", "")) + ("TraceReferenceOpaque-compressed8-no-mesh-proposals",) + tuple(
        "Path" + stage + "-compressed8" for stage in ("Generate", "Advance", "Traverse", "Shade", "Shadow", "MeshLight", "Continue", "Accumulate"))
    parser.add_argument("--shaders", nargs="+", choices=shaders, default=shaders)
    args = parser.parse_args()
    rga = shutil.which("rga")
    if not rga:
        parser.error("rga missing from PATH")
    if not args.dxc:
        parser.error("dxc missing from PATH, supply --dxc")
    dxc = args.dxc.resolve()
    root = args.out.resolve()
    root.mkdir(exist_ok=False, parents=True)
    results = {}
    for name in args.shaders:
        folder = root / name
        folder.mkdir()
        forward = name == "Shade-no-local-rays"
        material = name == "ResolveOpaqueMaterial"
        vertex = args.assets.resolve() / ("ViewVertex.dxil" if forward else "PreviewVertex.dxil")
        compute = name.startswith(("TraceReference", "Path"))
        shader = args.assets.resolve() / (name + ".dxil")
        identity = "" if compute else digest(vertex), digest(shader)
        inputs = subprocess.check_output([dxc, "-dumpbin", vertex], text=True) if forward else ""
        fmt = ("R8_UNORM" if "AmbientOcclusion" in name else
               "R32G32_UINT" if name.startswith("VisibilityLocalShadowMask") else "R32G32B32A32_FLOAT")
        if not compute:
            (folder / "state.gpso").write_text(pipeline(inputs, not material, fmt))
        (folder / "rs.hlsl").write_text(signature(material or name == "ShadeResolvedMaterial", compute))
        subprocess.run([dxc, "-T", "rootsig_1_0", "-E", "RS", "-Fo", "rs.bin", "rs.hlsl"], cwd=folder, check=True)
        stages = (["--cs-blob", shader] if compute else
                  ["--vs-blob", vertex, "--ps-blob", shader, "--gpso", folder / "state.gpso"])
        command = [rga, "-s", "dx12", "-c", "gfx1010", *stages,
                   "--rs-bin", folder / "rs.bin", "--binary", folder / "shader.bin",
                   "--isa", folder / "isa.txt", "-a", folder / "stats.csv"]
        with (folder / "rga.log").open("w") as log:
            subprocess.run(command, cwd=folder, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=420)
        metrics = analyze(folder, compute)
        if ("" if compute else digest(vertex), digest(shader)) != identity:
            raise RuntimeError(f"Shader changed during analysis of {name}")
        results[name] = dict(metrics, command=list(map(str, command)), vertex_sha256=identity[0],
                             shader_sha256=identity[1], rga_sha256=digest(Path(rga)), dxc_sha256=digest(dxc))
        print(name, {k: v for k, v in metrics.items() if k != "memory_opcodes"}, flush=True)
        (root / "rga.json").write_text(json.dumps(results, indent=2) + "\n")
    if args.publish_editor:
        publish_editor(results)


if __name__ == "__main__":
    main()
