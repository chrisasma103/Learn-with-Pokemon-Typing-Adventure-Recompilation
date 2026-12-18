#!/usr/bin/env python3
"""Build Learn with Pokemon: Typing Adventure (Europe / UZPP) Native Windows (.exe) Recompilation.

Works natively on Windows (with MinGW-w64 gcc/g++, e.g. MSYS2 MinGW64 or WinLibs)
and also supports cross-compilation from Linux via CC=x86_64-w64-mingw32-gcc CXX=x86_64-w64-mingw32-g++.

Usage:
    python3 tools/build_win.py                     # auto-detects any UZPP .nds ROM in project root
    python3 tools/build_win.py path/to/rom.nds     # builds using the specified ROM
    python3 tools/build_win.py --retranslate       # forces full retranslation from ROM
"""

import concurrent.futures
import glob
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find_uzpp_rom(explicit):
    if explicit:
        if not os.path.isfile(explicit):
            sys.exit(f"ERROR: ROM file not found: {explicit}")
        with open(explicit, "rb") as f:
            hdr = f.read(16)
        if len(hdr) < 16 or hdr[12:16] != b"UZPP":
            code = hdr[12:16].decode("ascii", "replace") if len(hdr) >= 16 else "?"
            sys.exit(f"ERROR: Unsupported ROM GameCode '{code}'. Expected 'UZPP' (Europe version).")
        return explicit
    for p in sorted(glob.glob(os.path.join(ROOT, "*.nds")) + glob.glob(os.path.join(ROOT, "*.NDS"))):
        try:
            with open(p, "rb") as f:
                hdr = f.read(16)
            if len(hdr) == 16 and hdr[12:16] == b"UZPP":
                return p
        except OSError:
            pass
    sys.exit(
        "ERROR: No Learn with Pokemon: Typing Adventure (Europe / UZPP) .nds ROM found.\n"
        f"Place your legally dumped Europe (UZPP) .nds ROM in:\n  {ROOT}\n"
        "or pass its path: build_windows.bat path\\to\\game.nds"
    )


def needs_rebuild(obj, deps):
    if not os.path.isfile(obj):
        return True
    om = os.path.getmtime(obj)
    for d in deps:
        if os.path.isfile(d) and os.path.getmtime(d) > om:
            return True
    return False


def main():
    os.chdir(ROOT)
    retranslate = False
    rom_arg = None
    for a in sys.argv[1:]:
        if a == "--retranslate":
            retranslate = True
        elif a in ("-h", "--help"):
            print(__doc__)
            return
        else:
            rom_arg = a

    cc = os.environ.get("CC", "gcc")
    cxx = os.environ.get("CXX", "g++")
    for tool in (cc, cxx):
        if shutil.which(tool) is None:
            sys.exit(
                f"ERROR: Missing required compiler '{tool}' in PATH.\n"
                "Install MinGW-w64 (GCC/G++) for Windows:\n"
                "  Option A (WinLibs): https://winlibs.com/ (extract and add mingw64\\bin to PATH)\n"
                "  Option B (MSYS2):   https://www.msys2.org/ -> pacman -S mingw-w64-x86_64-gcc\n"
            )

    rom = find_uzpp_rom(rom_arg)
    print(f"Using ROM: {rom}")

    # 1. Extract ROM if needed
    if not os.path.isfile("extracted/info.json"):
        print("[1/4] Extracting ROM binaries and 63 overlays...")
        subprocess.run([sys.executable, "tools/nds_rom.py", rom, "extracted"], check=True)

    # 2. Translate ARM9, 63 overlays (+ decrypted ov0d), and ARM7 to C
    if not os.path.isfile("generated/pta/overlays.c") or retranslate:
        print("[2/4] Translating NDS binaries to C...")
        shutil.rmtree("generated", ignore_errors=True)
        for p in glob.glob("build/obj_win/pta*"):
            shutil.rmtree(p, ignore_errors=True)
        subprocess.run([sys.executable, "tools/translate_pta.py"], check=True)

    # 3. Collect compile jobs
    obj_root = os.path.join("build", "obj_win")
    os.makedirs(os.path.join(obj_root, "runtime"), exist_ok=True)
    os.makedirs(os.path.join(obj_root, "menu"), exist_ok=True)

    jobs = []
    all_objs = []

    for d in sorted(glob.glob("generated/*/")):
        tag = os.path.basename(d.rstrip("/\\"))
        odir = os.path.join(obj_root, tag)
        os.makedirs(odir, exist_ok=True)
        for src in sorted(glob.glob(os.path.join(d, "*.c"))):
            obj = os.path.join(odir, os.path.splitext(os.path.basename(src))[0] + ".o")
            all_objs.append(obj)
            if needs_rebuild(obj, [src, "runtime/cpu.h"]):
                opt = "-O0" if os.path.getsize(src) > 5_000_000 else "-O1"
                cmd = [cc, opt, "-w", "-Iruntime", f"-Igenerated/{tag}"]
                if tag == "pta7":
                    cmd.append("-DCPU7")
                cmd += ["-c", src, "-o", obj]
                jobs.append((src, cmd))

    rt_hdrs = [
        "runtime/compat.h", "runtime/ds.h", "runtime/keyboard_pta.h",
        "runtime/save_pta.h", "runtime/menu.h", "runtime/gpu3d.h", "runtime/video.h",
    ]
    for src in sorted(glob.glob("runtime/*.c")):
        if os.path.basename(src) == "ventana_sdl.c":
            continue
        obj = os.path.join(obj_root, "runtime", os.path.splitext(os.path.basename(src))[0] + ".o")
        all_objs.append(obj)
        if needs_rebuild(obj, [src] + rt_hdrs):
            cmd = [cc, "-O2", "-w", "-Iruntime", "-c", src, "-o", obj]
            jobs.append((src, cmd))

    imgui_srcs = [
        "runtime/menu.cpp",
        "runtime/imgui/imgui.cpp",
        "runtime/imgui/imgui_draw.cpp",
        "runtime/imgui/imgui_tables.cpp",
        "runtime/imgui/imgui_widgets.cpp",
        "runtime/imgui/imgui_impl_opengl2.cpp",
    ]
    for src in imgui_srcs:
        obj = os.path.join(obj_root, "menu", os.path.splitext(os.path.basename(src))[0] + ".o")
        all_objs.append(obj)
        if needs_rebuild(obj, [src, "runtime/menu.h", "runtime/imgui/imconfig.h"]):
            cmd = [
                cxx, "-O2", "-w", "-Iruntime",
                "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics",
                "-c", src, "-o", obj,
            ]
            jobs.append((src, cmd))

    if jobs:
        njobs = int(os.environ.get("NJOBS", max(1, (os.cpu_count() or 2) - 1)))
        print(f"[3/4] Compiling {len(jobs)} units with {njobs} parallel jobs ({cc}/{cxx})...")

        def run_one(item):
            src, cmd = item
            r = subprocess.run(cmd)
            if r.returncode != 0:
                raise RuntimeError(f"Compilation failed: {src}")

        with concurrent.futures.ThreadPoolExecutor(max_workers=njobs) as ex:
            futs = [ex.submit(run_one, j) for j in jobs]
            for fut in concurrent.futures.as_completed(futs):
                fut.result()

    # 4. Link final native Windows executable (use @response file to avoid Windows 32KB cmdline limit)
    out_exe = os.path.join("build", "pokemon_typing_adventure.exe")
    rsp = os.path.join("build", "objs_win.rsp")
    with open(rsp, "w") as f:
        for o in all_objs:
            f.write('"' + o.replace("\\", "/") + '"\n')

    print(f"[4/4] Linking {out_exe}...")
    link_cmd = [
        cxx, "-O2", "-o", out_exe, f"@{rsp}",
        "-lopengl32", "-lgdi32", "-lwinmm", "-lxinput", "-lhid", "-lsetupapi",
        "-static-libgcc", "-static-libstdc++",
        "-Wl,--stack,268435456",
        "-mwindows",
    ]
    subprocess.run(link_cmd, check=True)
    print(f"SUCCESS: {out_exe}")


if __name__ == "__main__":
    main()
