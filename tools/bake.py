"""Compile the fixed shaders of the add-on into headers.

    python -I tools/bake.py build/generated

The ray tracing passes go through dxc of the Windows SDK, the small Direct3D 11
shaders through d3dcompiler_47.dll. Nothing here needs the game or a graphics
card. The C++ sources check at compile time that the headers belong to them.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import ctypes as C
import os
import re
import subprocess
import sys

SRC = Path(__file__).resolve().parents[1] / "src"
PASSES = {
    "dxr/screen_rt.hlsl": "updateFaces traceScreen reduceLobe resolveLobe composeScreen composeLive traceLamps filterLamps",
    "glow/glow_rt.hlsl": "colourGlow pickGlow traceGlow filterGlow composeGlow composeGlowLive",
}
# name, file, string literal, entry point, target
KERNELS = (
    ("reflection", "reflection_motion/resolve_cs.h", "source", b"main", b"cs_5_0"),
    ("motion", "motion/motion.h", "source", b"main", b"cs_5_0"),
    ("reveal", "motion/reveal.h", "cs", b"main", b"cs_5_0"),
    ("materialEvent", "screen/material_event.h", "materialEventPS", b"pixel", b"ps_5_0"),
    ("mirrorMotion", "reflection_map/mirror_motion.h", "source", b"main", b"cs_5_0"),
    ("mirrorImage", "reflection_map/mirror_motion.h", "capture", b"main", b"ps_5_0"),
)
SELECT, POSE, WIND = (("motion/gpu.h", "selectHlsl"), ("motion/capture.h", "poseShader"), ("motion/wind.h", "windShader"))
WIND_LAYOUTS = 11

P, S = C.c_void_p, C.c_size_t
DLL = C.WinDLL("d3dcompiler_47.dll", winmode=0x800)
DLL.D3DCompile.argtypes = [C.c_char_p, S, C.c_char_p, P, P, C.c_char_p, C.c_char_p,
                           C.c_uint, C.c_uint, C.POINTER(P), C.POINTER(P)]
DLL.D3DCompile.restype = C.c_long


def blob(p):
    table = C.cast(p, C.POINTER(C.POINTER(P))).contents

    def call(i, result):
        return C.WINFUNCTYPE(result, P)(table[i])(p)
    try:
        return C.string_at(call(3, P), call(4, S))
    finally:
        call(2, C.c_uint)


def compile_shader(src, label, entry, target, defines=()):
    result, errors = P(), P()
    flat = [v for item in defines for v in item] + [None, None]
    macros = (C.c_char_p * len(flat))(*flat)
    hr = DLL.D3DCompile(src, len(src), label.encode(), macros, None, entry, target, 1 << 15, 0,
                        C.byref(result), C.byref(errors))
    message = blob(errors).decode(errors="replace") if errors else ""
    if hr < 0:
        raise SystemExit(f"{label}: {message or hex(hr & 0xFFFFFFFF)}")
    return blob(result)


def literal(file, name):
    text = (SRC / file).read_text(encoding="utf-8")
    found = re.findall(r'char\s+' + name + r'\[\]\s*=\s*R"(\w*)\((.*?)\)\1";', text, re.S)
    if len(found) != 1:
        raise SystemExit(f"{file}: no single shader named {name}")
    return found[0][1].encode("utf-8")


def fingerprint(data):
    value = 2166136261
    for b in data:
        value = (value ^ b) * 16777619 & 0xFFFFFFFF
    return value


def array(name, code):
    rows = [",".join(map(str, code[i:i + 36])) + "," for i in range(0, len(code), 36)]
    return [f"alignas(16) inline constexpr unsigned char {name}[]={{", *rows, "};"]


def write(file, lines):
    data = "\n".join(lines).encode()
    if not file.exists() or file.read_bytes() != data:
        file.write_bytes(data)


def kernels(out):
    lines = ["#pragma once", "#include <cstddef>", "#include <cstdint>", "namespace garden_baked {",
             "template<std::size_t N> constexpr std::uint32_t sourceId(const char (&a)[N]) {",
             "    std::uint32_t v=2166136261u;",
             "    for(std::size_t i=0;i+1<N;i++)v=(v^static_cast<unsigned char>(a[i]))*16777619u;",
             "    return v;", "}"]
    for name, file, text, entry, target in KERNELS:
        src = literal(file, text)
        lines.append(f"inline constexpr std::uint32_t {name}Source=0x{fingerprint(src):08x}u;")
        lines += array(name, compile_shader(src, name, entry, target))
    write(out / "motion_baked.h", lines + ["}", ""])


def replay(out):
    """Every layout of the motion pass. Layouts with equal bytecode share it."""
    select, pose, wind = (literal(*item) for item in (SELECT, POSE, WIND))
    lines = ["#pragma once", '#include "motion_baked.h"', "namespace garden_baked {",
             "struct Blob {const unsigned char* data=nullptr;std::size_t size=0;};",
             f"inline constexpr int replayWindLayouts={WIND_LAYOUTS};"]
    for name, src in (("select", select), ("pose", pose), ("wind", wind)):
        lines.append(f"inline constexpr std::uint32_t {name}Source=0x{fingerprint(src):08x}u;")
    known, table = {}, []
    for plant in range(2):
        row = []
        for kind in range(WIND_LAYOUTS):
            cell = []
            for entry, target in ((b"vsMain", b"vs_5_0"), (b"psMain", b"ps_5_0")):
                if kind >= (WIND_LAYOUTS if plant else 2):
                    cell.append("{}")
                    continue
                defines = [(b"TYPE" if plant else b"TANGENT_LAYOUT", str(kind).encode())]
                code = compile_shader(select + (wind if plant else pose), "replay", entry, target, defines)
                if code not in known:
                    known[code] = f"replayCode{len(known)}"
                    lines += array(known[code], code)
                cell.append(f"{{{known[code]},sizeof({known[code]})}}")
            row.append("{" + ",".join(cell) + "}")
        table.append(" {" + ",".join(row) + "},")
    lines += ["// [plant][layout][pixel shader]", f"inline constexpr Blob replay[2][{WIND_LAYOUTS}][2]={{", *table, "};", "}", ""]
    write(out / "replay_baked.h", lines)


def passes(out):
    kits = Path(os.environ["ProgramFiles(x86)"]) / "Windows Kits/10/bin"
    found = sorted(kits.glob("*/x64/dxc.exe"), key=lambda p: [int(v) for v in p.parents[1].name.split(".")])
    if not found:
        raise SystemExit("dxc.exe is missing, install the Windows 11 SDK")

    def run(item):
        file, entry = item
        header = out / f"{entry}.h"
        done = subprocess.run([str(found[-1]), "-nologo", "-HV", "2021", "-T", "cs_6_5", "-O3", "-WX", "-Qstrip_debug",
                               "-Qstrip_reflect", "-E", entry, "-Fh", str(header), "-Vn", entry, str(SRC / file)],
                              capture_output=True, text=True)
        if done.returncode:
            raise SystemExit(f"{entry}: {done.stderr or done.stdout}")
    with ThreadPoolExecutor(4) as pool:
        list(pool.map(run, [(file, entry) for file, names in PASSES.items() for entry in names.split()]))


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    kernels(out)
    replay(out)
    passes(out)
    print("shaders:", out)


if __name__ == "__main__":
    main()
