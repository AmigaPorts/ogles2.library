#!/usr/bin/env python3
"""Compile Mesa's GLSL frontend and Nouveau Maxwell code generator for AmigaOS."""
import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
PORT = HERE.parent / "v3dglslc"
sys.path.insert(0, str(PORT))
import replay


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mesa", type=Path, required=True, help="patched Mesa source directory")
    parser.add_argument("--build", type=Path, required=True, help="configured native Meson build")
    parser.add_argument("--out", type=Path, required=True, help="68k build output directory")
    parser.add_argument("-j", "--jobs", type=int, default=os.cpu_count())
    args = parser.parse_args()
    source = args.mesa.resolve()
    build = args.build.resolve()
    output = args.out.resolve()
    output.mkdir(parents=True, exist_ok=True)

    compiler = shutil.which("m68k-amigaos-g++")
    if not compiler:
        parser.error("put the project m68k-amigaos GCC toolchain on PATH")

    replay.GCC16 = compiler.removesuffix("g++")
    replay.MESA_BUILD = str(build)
    replay.MESA_SRC = str(source)

    db = json.loads((build / "compile_commands.json").read_text())
    libs = {replay.LIBS[k] for k in ("util", "c11", "blake3", "compiler", "nir", "glcpp",
                                      "glsl", "glsl_standalone", "glsl_util")}
    libs.add("src/compiler/glsl/glcpp/libglcpp_standalone.a.p")

    def rewrite(entry):
        words = shlex.split(entry["command"])
        if Path(words[0]).name == "ccache":
            words.pop(0)
        return replay.rewrite(dict(entry, command=shlex.join(words)), str(output), ["-O2"])

    entries = []
    for entry in db:
        target = entry["output"].partition(".a.p/")[0] + ".a.p"
        path = (build / entry["file"]).resolve()
        rel = path.relative_to(source).as_posix() if path.is_relative_to(source) else str(path)
        if rel in replay.EXCLUDE or path.suffix.lower() in (".s", ".asm"):
            continue
        if target in libs or rel == "src/gallium/auxiliary/tgsi/tgsi_from_mesa.c" or "/nouveau/codegen/" in rel:
            entries.append(entry)

    def compile_entry(entry):
        command, obj, _ = rewrite(entry)
        path = Path(obj)
        path.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(command, cwd=build, check=True)
        return path

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        objects = list(pool.map(compile_entry, entries))

    reference = next(entry for entry in db if entry["file"].endswith("/glsl/gl_nir_linker.c"))
    cmd, obj, _ = rewrite(reference)
    main_object = output / "gm206glslc.o"
    cmd[1:1] = ["-I" + str(source / subdir) for subdir in ("src/gallium/drivers",
                    "src/gallium/drivers/nouveau/codegen", "src/gallium/auxiliary")]
    cmd = [str(HERE / "gm206glslc.c") if arg == reference["file"] else
           str(main_object) if arg == obj else arg for arg in cmd]
    subprocess.run(cmd, check=True, cwd=build)

    reference = next(entry for entry in db if entry["file"].endswith("/glsl/standalone.cpp"))
    cmd, obj, _ = rewrite(reference)
    frontend_object = output / "frontend.o"
    cmd = [str(HERE / "frontend.cpp") if arg == reference["file"] else
           str(frontend_object) if arg == obj else arg for arg in cmd]
    subprocess.run(cmd, check=True, cwd=build)

    worker_object = output / "worker.o"
    subprocess.run([replay.GCC16 + "gcc", *replay.TARGET, "-std=gnu11", "-O2",
                    "-c", HERE / "worker.c", "-o", worker_object], check=True)

    archives = []
    for target in sorted({path.parent for path in objects}):
        archive = output / target.name.removesuffix(".p")
        # A fresh archive drops members removed from Meson's source list.
        archive.unlink(missing_ok=True)
        members = [str(path) for path in objects if path.parent == target]
        subprocess.run([replay.GCC16 + "ar", "rcs", archive, *sorted(members)], check=True)
        archives.append(archive)

    compat = []
    for name in ("amiga_compat", "amiga_malloc", "qsort", "os_amiga"):
        obj = output / (name + ".o")
        subprocess.run([replay.GCC16 + "gcc", "-std=gnu11", "-O2", "-D_GNU_SOURCE",
                        "-I" + str(source / "include"), *replay.TARGET, *replay.ADD,
                        "-c", PORT / "compat" / (name + ".c"), "-o", obj], check=True)
        compat.append(obj)

    subprocess.run([compiler, *replay.TARGET, *replay.TARGET_CXX, "-o", output / "gm206glslc",
                    main_object, frontend_object, worker_object, *compat, "-Wl,--start-group", *archives, "-Wl,--end-group",
                    "-lstdc++", "-lpthread", "-latomic", "-lm"], check=True)


if __name__ == "__main__":
    main()
