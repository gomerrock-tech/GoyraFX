#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Packs CapturaFX's upscaling networks (CFXSR and Anime4K, already HLSL) as
Direct3D bytecode for src/gfx/NetScaler.cpp.

  pack-networks.py <CapturaFX/nativo/shaders/mpv> <output.bin> <compiler command...>

The command gets: <in.hlsl> <profile> <out.dxbc>  (entry point main).
"""
import json, struct, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

NETS = ["cfxsr_x2", "cfxsr_x4", "anime4k_rapida", "anime4k_normal", "anime4k_alta"]
VERTEX = """float4 main(uint id : SV_VertexID) : SV_Position
{ return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0); }"""

def text(s):
    b = (s or "").encode()
    return struct.pack("<H", len(b)) + b

def main():
    source, output, command = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3:]
    work = Path(tempfile.mkdtemp())
    jobs = [("vs_5_0", VERTEX)]
    nets = []
    for name in NETS:
        passes = json.loads((source / f"{name}.json").read_text("utf-8"))["passes"]
        nets.append((name, passes, len(jobs)))
        jobs += [("ps_5_0", p["hlsl"]) for p in passes]

    def build(i):
        src, out = work / f"{i}.hlsl", work / f"{i}.dxbc"
        src.write_text(jobs[i][1], "utf-8")
        r = subprocess.run(command + [str(src), jobs[i][0], str(out)], capture_output=True, text=True)
        if not out.exists():
            raise SystemExit(f"shader {i}: {r.stdout}{r.stderr}")
        return out.read_bytes()
    with ThreadPoolExecutor(2) as pool:
        code = list(pool.map(build, range(len(jobs))))

    index = struct.pack("<I", len(code)) + b"".join(struct.pack("<I", len(c)) for c in code) + struct.pack("<I", len(nets))
    for name, passes, first in nets:
        index += text(name) + struct.pack("<II", first, len(passes))
        for p in passes:
            index += struct.pack("<B", len(p["binds"])) + b"".join(text(b) for b in p["binds"])
            index += text(p["save"]) + text(p["width"]) + text(p["height"]) + text(p["when"])
    output.write_bytes(b"GOYNET01" + struct.pack("<I", len(index)) + index + b"".join(code))
    print(f"{output}: {len(nets)} networks, {len(code)} shaders, {output.stat().st_size} bytes")

if __name__ == "__main__":
    main()
