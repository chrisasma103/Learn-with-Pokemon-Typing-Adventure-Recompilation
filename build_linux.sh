#!/bin/sh
# Build Learn with Pokemon: Typing Adventure (Europe / UZPP) Native Linux Recompilation.
# Usage:
#   ./build_linux.sh                     (auto-detects any UZPP .nds ROM in this folder)
#   ./build_linux.sh /path/to/game.nds   (builds using the specified ROM)
#   ./build_linux.sh --retranslate       (forces full retranslation from ROM)
set -e
cd "$(dirname "$0")"

RETRANSLATE=0
ROM=""
for arg in "$@"; do
    case "$arg" in
        --retranslate) RETRANSLATE=1 ;;
        --help|-h)
            echo "Usage: ./build_linux.sh [path/to/rom.nds] [--retranslate]"
            exit 0
            ;;
        *) ROM="$arg" ;;
    esac
done

CC="${CC:-gcc}"
CXX="${CXX:-g++}"
for p in python3 "$CC" "$CXX" sdl2-config; do
    if ! command -v "$p" >/dev/null 2>&1; then
        echo "ERROR: Missing required tool '$p'."
        echo "Install build dependencies first:"
        echo "  Ubuntu/Debian: sudo apt install build-essential python3 libsdl2-dev libgl-dev"
        echo "  Fedora:        sudo dnf install gcc gcc-c++ python3 SDL2-devel mesa-libGL-devel"
        echo "  Arch:          sudo pacman -S base-devel python sdl2 mesa"
        exit 1
    fi
done

if [ -z "$ROM" ]; then
    ROM="$(python3 -c '
import glob, sys
for p in sorted(glob.glob("*.nds") + glob.glob("*.NDS")):
    try:
        with open(p, "rb") as f:
            hdr = f.read(16)
        if len(hdr) == 16 and hdr[12:16] == b"UZPP":
            print(p)
            sys.exit(0)
    except OSError:
        pass
' 2>/dev/null || true)"
fi

if [ -z "$ROM" ] || [ ! -f "$ROM" ]; then
    echo "ERROR: No Learn with Pokemon: Typing Adventure (Europe / UZPP) .nds ROM found."
    echo "Place your legally dumped Europe (UZPP) .nds ROM in $(pwd) or pass its path:"
    echo "  ./build_linux.sh /path/to/Learn_with_Pokemon_Typing_Adventure_Europe.nds"
    exit 1
fi

# Verify ROM header GameCode == UZPP
python3 - "$ROM" <<'EOF'
import sys
with open(sys.argv[1], "rb") as f:
    hdr = f.read(16)
if len(hdr) < 16 or hdr[12:16] != b"UZPP":
    code = hdr[12:16].decode("ascii", "replace") if len(hdr) >= 16 else "?"
    print(f"ERROR: Unsupported ROM GameCode '{code}'. Expected 'UZPP' (Europe version).")
    sys.exit(1)
EOF

echo "Using ROM: $ROM"

# 1. Extract ROM if needed
if [ ! -f extracted/info.json ]; then
    echo "[1/4] Extracting ROM binaries and 63 overlays..."
    python3 tools/nds_rom.py "$ROM" extracted
fi

# 2. Translate ARM9, 63 overlays (+ decrypted ov0d), and ARM7 to C
if [ ! -f generated/pta/overlays.c ] || [ "$RETRANSLATE" = "1" ]; then
    echo "[2/4] Translating NDS binaries to C..."
    rm -rf generated build/obj/pta*
    python3 tools/translate_pta.py
fi

# 3. Compile all generated C files and runtime in parallel
mkdir -p build/obj/runtime build/obj/menu
NJOBS="${NJOBS:-$(nproc)}"
[ "$NJOBS" -gt 1 ] && NJOBS=$((NJOBS - 1))

CFLAGS_GEN="-O1 -w -Iruntime -D_GNU_SOURCE"
CFLAGS="-O2 -w -Iruntime -D_GNU_SOURCE"
CXXFLAGS="-O2 -w -Iruntime -fno-exceptions -fno-rtti -fno-threadsafe-statics -D_GNU_SOURCE"
SDL_CFLAGS="$(sdl2-config --cflags)"

list_jobs() {
    for d in generated/*/; do
        d=$(basename "$d")
        mkdir -p "build/obj/$d"
        for f in "generated/$d"/*.c; do
            [ -f "$f" ] || continue
            o="build/obj/$d/$(basename "$f" .c).o"
            if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ runtime/cpu.h -nt "$o" ]; then
                echo "C|$f|$o|$d"
            fi
        done
    done
    for f in runtime/*.c; do
        case "$f" in runtime/ventana.c) continue;; esac
        o="build/obj/runtime/$(basename "$f" .c).o"
        if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ runtime/compat.h -nt "$o" ] || [ runtime/ds.h -nt "$o" ] || [ runtime/keyboard_pta.h -nt "$o" ] || [ runtime/save_pta.h -nt "$o" ] || [ runtime/menu.h -nt "$o" ]; then
            echo "RT|$f|$o|runtime"
        fi
    done
    for f in runtime/menu.cpp runtime/imgui/imgui.cpp runtime/imgui/imgui_draw.cpp runtime/imgui/imgui_tables.cpp \
             runtime/imgui/imgui_widgets.cpp runtime/imgui/imgui_impl_opengl2.cpp; do
        o="build/obj/menu/$(basename "$f" .cpp).o"
        if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ runtime/menu.h -nt "$o" ] || [ runtime/imgui/imconfig.h -nt "$o" ]; then
            echo "CXX|$f|$o|menu"
        fi
    done
}

TOTAL=$(list_jobs | wc -l)
if [ "$TOTAL" -gt 0 ]; then
    echo "[3/4] Compiling $TOTAL units with $NJOBS parallel jobs ($CC/$CXX)..."
    list_jobs | CC="$CC" CXX="$CXX" CFLAGS_GEN="$CFLAGS_GEN" CFLAGS="$CFLAGS" CXXFLAGS="$CXXFLAGS" SDL_CFLAGS="$SDL_CFLAGS" \
        xargs -P "$NJOBS" -I{} sh -c '
            IFS="|" read -r kind src obj dir <<EOF
{}
EOF
            if [ "$kind" = "C" ]; then
                extra="-Igenerated/$dir"
                [ "$dir" = "pta7" ] && extra="$extra -DCPU7"
                sz=$(stat -c%s "$src" 2>/dev/null || echo 0)
                if [ "$sz" -gt 5000000 ]; then
                    "$CC" -O0 -w -Iruntime -D_GNU_SOURCE $extra -c "$src" -o "$obj" || { echo "FAILED: $src"; exit 255; }
                else
                    "$CC" $CFLAGS_GEN $extra -c "$src" -o "$obj" || { echo "FAILED: $src"; exit 255; }
                fi
            elif [ "$kind" = "RT" ]; then
                "$CC" $CFLAGS $SDL_CFLAGS -c "$src" -o "$obj" || { echo "FAILED: $src"; exit 255; }
            else
                "$CXX" $CXXFLAGS -c "$src" -o "$obj" || { echo "FAILED: $src"; exit 255; }
            fi
        '
fi

# 4. Link final native Linux executable
echo "[4/4] Linking build/pokemon_typing_adventure..."
"$CC" -O2 -o build/pokemon_typing_adventure build/obj/*/*.o $(sdl2-config --libs) -lGL -lpthread -lm
echo "SUCCESS: build/pokemon_typing_adventure"
