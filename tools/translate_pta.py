"""Translate Learn with Pokemon: Typing Adventure (Europe / UZPP) NDS binaries to C.

    python3 tools/translate_pta.py   -> generated/pta/*.c (ARM9),
                                        generated/pta_o*/*.c (ARM9 overlays + decrypted ov0),
                                        generated/pta7/*.c (ARM7)
"""

import json
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(__file__))
import recomp  # noqa: E402
from recomp import Image, Recomp  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


# Indirect-call and decrypted Overlay 0 entry points required for UZPP (Europe)
BUILTIN_ARM9_ENTRIES = [
    (0x020F5940, False),
    (0x020F5A5C, False),
    (0x020F5B78, False),
    (0x020F5C94, False),
    (0x020F65EC, False),
    (0x020F678C, False),
    (0x020F692C, False),
    (0x020F6ACC, False),
    (0x020F7284, False),
    (0x020F735C, False),
    (0x020F74EC, False),
    (0x020F7C98, False),
    (0x0209B1AC, True),
    (0x02102BDE, True),
    (0x0210894C, True),
]


def extra_entries(filename):
    out = list(BUILTIN_ARM9_ENTRIES) if filename == "faltan.txt" else []
    path = os.path.join(ROOT, filename)
    if os.path.exists(path):
        with open(path) as f:
            for line in f:
                line = line.strip()
                if line and not line.startswith("#"):
                    out.append((int(line[2:], 16), True) if line.startswith("T:") else (int(line, 16), False))
    return out


def translate(name, img, entries, hooks, folder, write=True, **kw):
    t0 = time.time()
    print(f"{name}:")
    patches = kw.pop("parches", None)
    rc = Recomp(img, entries, hooks, **kw)
    if patches:
        rc.parches = patches
    rc.discover(log=lambda m: print("  " + m), prologos=True)
    thumb = sum(1 for k in rc.funcs if k[1])
    print(f"  ARM: {len(rc.funcs) - thumb} funcs, Thumb: {thumb}")
    if write:
        files = rc.write(os.path.join(ROOT, "generated", folder))
        print(f"  {len(files)} C files in generated/{folder} ({time.time() - t0:.1f} s)")
    return rc


def bridges(d, ram):
    """ARM veneer/bridge functions without push lr (ldr ip, =target ... bx ip)."""
    res = set()
    for o in range(4, len(d) - 16, 4):
        if struct.unpack_from("<I", d, o)[0] & 0xFFFFF000 != 0xE59FC000:
            continue
        prev = struct.unpack_from("<I", d, o - 4)[0]
        if prev >> 28 == 0xE and prev & 0x0FFFFFF0 != 0x012FFF10:
            continue
        nxt = struct.unpack_from("<3I", d, o + 4)
        if 0xE12FFF1C in nxt and all(w >> 28 == 0xE for w in nxt[:nxt.index(0xE12FFF1C)]):
            res.add((ram + o, False))
    return res


def decrypt_overlay0(raw_ov0, ram0):
    """Emulate Overlay 0's MetaFortress self-decryptor (A_020F6F84) so all decrypted
    code regions in Overlay 0 can be statically translated alongside the raw stubs."""
    buf = bytearray(raw_ov0)
    stubs = []
    for o in range(4, len(buf) - 8, 4):
        if struct.unpack_from("<I", buf, o)[0] == 0xE2900004:
            stubs.append(ram0 + o - 4)

    decrypted_entries = set()
    for stub_addr in stubs:
        w2 = struct.unpack_from("<I", buf, stub_addr + 8 - ram0)[0]
        off24 = w2 & 0xFFFFFF
        if off24 & 0x800000:
            off24 -= 0x1000000
        dec_addr = stub_addr + 8 + 8 + (off24 << 2)
        i_key = struct.unpack_from("<I", buf, dec_addr + 0x0C - ram0)[0]
        i_off = struct.unpack_from("<I", buf, dec_addr + 0x10 - ram0)[0]
        key_addr = (dec_addr + 0x0C + 8) + (i_key & 0xFFF)
        base_ref_addr = (dec_addr + 0x10 + 8) + (i_off & 0xFFF)
        key0 = struct.unpack_from("<I", buf, key_addr - ram0)[0]
        base_ref = struct.unpack_from("<I", buf, base_ref_addr - ram0)[0]

        r0 = stub_addr + 12
        for k in range(3):
            struct.pack_into("<I", buf, stub_addr + 4 * k - ram0, 0)
        while True:
            r3 = struct.unpack_from("<I", buf, r0 - ram0)[0]
            r1 = struct.unpack_from("<I", buf, r0 + 4 - ram0)[0]
            if r1 == 0 and r3 == 0:
                break
            cnt = ((r1 - base_ref - 0x2200) & 0xFFFFFFFF) >> 2
            r4 = (r3 - 0x2200) & 0xFFFFFFFF
            r5 = (r4 + (cnt << 2)) & 0xFFFFFFFF
            decrypted_entries.add((r4, False))
            r6 = key0
            while r4 < r5:
                val = struct.unpack_from("<I", buf, r4 - ram0)[0]
                dec = (val ^ r6) & 0xFFFFFFFF
                tmp = (dec - (dec >> 8)) & 0xFFFFFFFF
                struct.pack_into("<I", buf, r4 - ram0, dec)
                r6 = (r6 ^ tmp) & 0xFFFFFFFF
                r4 += 4
            struct.pack_into("<I", buf, r0 - ram0, 0)
            struct.pack_into("<I", buf, r0 + 4 - ram0, 0)
            r0 += 8
            if struct.unpack_from("<I", buf, r0 - ram0)[0] == 0:
                break

    # Stage 2: MetaFortress call-gate RC4-variant decryption (A_020F7044 -> A_020F6528 -> A_020F62FC)
    # Decrypts all 12 on-demand call-gated functions in Overlay 0 (020F5940..020F83F0).
    s_init = struct.unpack_from("<I", buf, 0x020F60E8 + 0x6C - ram0)[0]
    s_step = struct.unpack_from("<I", buf, 0x020F60EC + 0x6C - ram0)[0]
    b_delta = struct.unpack_from("<I", buf, 0x020F63B8 + 0xF4 - ram0)[0]
    s2_base_ref = struct.unpack_from("<I", buf, 0x020F7100 - ram0)[0]
    s2_key0 = 0x89EDE4EA

    for o in range(12, len(buf) - 4, 4):
        if struct.unpack_from("<I", buf, o)[0] != 0x6A0F71E8:
            continue
        addr_enc = struct.unpack_from("<I", buf, o - 12)[0]
        size_enc = struct.unpack_from("<I", buf, o - 8)[0]
        size = (size_enc - (s2_base_ref + 0x2200)) & 0xFFFFFFFF
        addr = (addr_enc - 0x2200) & 0xFFFFFFFF
        if not (ram0 <= addr and addr + size <= ram0 + len(buf) and (size & 3) == 0):
            continue
        decrypted_entries.add((addr, False))

        k0 = (s2_key0 ^ size) & 0xFFFFFFFF
        k1 = (((s2_key0 >> 24) | ((s2_key0 << 8) & 0xFFFFFFFF)) ^ size) & 0xFFFFFFFF
        k2 = (((s2_key0 >> 16) | ((s2_key0 << 16) & 0xFFFFFFFF)) ^ size) & 0xFFFFFFFF
        k3 = (((s2_key0 >> 8) | ((s2_key0 << 24) & 0xFFFFFFFF)) ^ size) & 0xFFFFFFFF
        key_bytes = struct.pack("<4I", k0, k1, k2, k3)

        sbox = bytearray(256)
        v = s_init
        for i in range(0, 256, 4):
            struct.pack_into("<I", sbox, i, v)
            v = (v + s_step) & 0xFFFFFFFF
        prev = 0xAA
        si = sj = k_idx = j = 0
        for r7 in range(255, -1, -1):
            j = (j + key_bytes[k_idx] + sbox[r7]) & 0xFF
            k_idx = (k_idx + 1) % 16
            sbox[r7], sbox[j] = sbox[j], sbox[r7]

        prev_b3 = 0
        for off in range(0, size, 4):
            pos = addr - ram0 + off
            b3_orig = buf[pos + 3]
            buf[pos + 3] = (b3_orig - prev_b3) & 0xFF
            word = struct.unpack_from("<I", buf, pos)[0]
            prev_b3 = b3_orig

            b3 = (word >> 24) & 0xFF
            if (b3 & 0x0E) != 0x0A:
                cls = 0
            elif (b3 & 0xF0) == 0xF0:
                cls = 1
            else:
                cls = 2 if (b3 & 1) else 3

            if cls in (1, 3):
                low24 = ((word & 0xFFFFFF) + b_delta) & 0xFFFFFF
                top8 = (word & 0xFF000000) ^ 0x01000000
                struct.pack_into("<I", buf, pos, top8 | low24)
            else:
                for k in range(3):
                    si = (si + 1 + prev) & 0xFF
                    v_i = sbox[si]
                    sj = (sj + v_i + prev) & 0xFF
                    v_j = sbox[sj]
                    sbox[sj], sbox[si] = v_i, v_j
                    ks = sbox[(v_i + v_j) & 0xFF]
                    c_b = buf[pos + k]
                    buf[pos + k] = c_b ^ ks
                    prev = c_b
                if cls == 2:
                    buf[pos + 3] ^= 1
            prev = (prev - b3_orig) & 0xFFFFFFFF

    # Post-init self-patched return at 020F6F1C (bx lr)
    if ram0 <= 0x020F6F1C < ram0 + len(buf) - 4:
        struct.pack_into("<I", buf, 0x020F6F1C - ram0, 0xE12FFF1E)
        decrypted_entries.add((0x020F6F1C, False))

    return bytes(buf), decrypted_entries


def overlays(ext, info, fixed_funcs, img9=None, write=True):
    ovs = list(info["overlays9"])
    data = {}
    for ov in ovs:
        with open(os.path.join(ext, f"overlay9_{ov['id']}.bin"), "rb") as f:
            data[ov["id"]] = f.read()

    # Add decrypted shadow of Overlay 0 ("0d") so post-decryption calls match by signature
    ov0_info = next(ov for ov in ovs if ov["id"] == 0)
    ov0_dec, ov0_dec_entries = decrypt_overlay0(data[0], ov0_info["ram"])
    all_specs = [(str(ov["id"]), ov["ram"], data[ov["id"]], ov["sinit_start"], ov["sinit_end"], set()) for ov in ovs]
    all_specs.append(("0d", ov0_info["ram"], ov0_dec, 0, 0, ov0_dec_entries))

    missing = extra_entries("faltan.txt")
    cross = {spec[0]: set() for spec in all_specs}

    for _pass in range(2):
        rcs = {}
        for tag, ram, d, sinit_s, sinit_e, extra_e in all_specs:
            img = Image()
            img.add(ram, d)
            entries = set(cross[tag]) | set(extra_e)
            for a in range(sinit_s, sinit_e, 4):
                if ram <= a < ram + len(d) - 3:
                    v = struct.unpack_from("<I", d, a - ram)[0]
                    if v:
                        entries.add((v & ~1, True) if v & 1 else (v, False))
            entries |= bridges(d, ram)
            if tag == "0":
                # Ensure all unencrypted stubs & decryptor are entry points
                for o in range(4, len(d) - 8, 4):
                    if struct.unpack_from("<I", d, o)[0] == 0xE2900004:
                        entries.add((ram + o - 4, False))
                entries.add((0x020F6F84, False))
                entries.add((0x020F6F1C, False))
            weak = {k for k in missing if ram <= k[0] < ram + len(d) and img.has(k[0], 2)}
            entries = {k for k in entries if img.has(k[0], 2)}
            rcs[tag] = translate(
                f"overlay {tag}", img, sorted(entries), None, f"pta_o{tag}", write=False,
                prefix=f"_o{tag}", disp="dispatch", external=fixed_funcs, firmas=True, debiles=weak
            )

        found_new = False
        for tag, rc in rcs.items():
            for k in rc.fuera:
                for otag, oram, od, _, _, _ in all_specs:
                    if otag != tag and oram <= k[0] < oram + len(od):
                        if k not in cross[otag]:
                            cross[otag].add(k)
                            found_new = True
        if not found_new:
            break

    to_fixed = {k for rc in rcs.values() for k in rc.fuera if img9 and img9.has(k[0], 2) and k not in fixed_funcs}
    if not write:
        return to_fixed

    used = []
    for tag, rc in rcs.items():
        if not rc.funcs:
            continue
        rc.write(os.path.join(ROOT, "generated", f"pta_o{tag}"))
        used.append(tag)

    spec_by_tag = {tag: (ram, d) for tag, ram, d, _, _, _ in all_specs}
    def fnv1a(buf):
        h = 2166136261
        for b in buf:
            h = ((h ^ b) * 16777619) & 0xFFFFFFFF
        return h

    lines = ['#include "cpu.h"\n']
    for tag in used:
        lines.append(f"extern const FuncEntryOv g_funcs_o{tag}[];\nextern const size_t g_nfuncs_o{tag};\n")
    lines.append("\nconst TablaOv g_overlays[] = {\n")
    for tag in used:
        lines.append(f"    {{g_funcs_o{tag}, &g_nfuncs_o{tag}}},\n")
    if not used:
        lines.append("    {0, 0},\n")
    lines.append(f"}};\nconst size_t g_noverlays = {len(used)};\n")
    lines.append("\ntypedef struct { uint32_t base, len, hlen, hash; } OvSig;\n")
    lines.append("const OvSig g_overlay_sigs[] = {\n")
    for tag in used:
        ram, d = spec_by_tag[tag]
        # Overlay 0 (o0 / o0d) is unique at its base and mutates in-place when decrypting;
        # use hlen=0 so buscar_ov distinguishes o0 vs o0d by per-function firma.
        if tag in ("0", "0d"):
            lines.append(f"    {{0x{ram:08X}u, 0x{len(d):X}u, 0u, 0u}},\n")
        else:
            hlen = min(len(d), 1024)
            lines.append(f"    {{0x{ram:08X}u, 0x{len(d):X}u, {hlen}u, 0x{fnv1a(d[:hlen]):08X}u}},\n")
    if not used:
        lines.append("    {0, 0, 0, 0},\n")
    lines.append("};\n")
    Recomp._save(os.path.join(ROOT, "generated", "pta", "overlays.c"), "".join(lines))
    print(f"Translated {len(used)} overlays (including decrypted ov0d)")
    return to_fixed


def arm9(ext, info, extra=(), write=True):
    with open(os.path.join(ext, "arm9.bin"), "rb") as f:
        arm9_data = f.read()
    ram = info["arm9_ram"]
    img = Image()
    img.add(ram, arm9_data[:info["module_params"]["autoload_start"] - ram])
    for a in info["autoloads"]:
        img.add(a["ram"], arm9_data[a["offset"]:a["offset"] + a["size"]])

    hooks = {
        # NitroSDK OS thread context switching (UZPP EUR)
        (0x02099DC0, False): ("hle_save_context", False),            # OS_SaveContext
        (0x02099E0C, False): ("hle_load_context", False),            # OS_LoadContext
        (0x02099D54, False): ("hle_init_context", False, "antes"),   # OS_InitContext
        # Native PC keyboard peripheral integration (replaces Bluetooth ring buffer pop)
        (0x0205AEB8, True): ("pta_get_input", False),                # GetInput
        # Skip "A Nintendo Wireless Keyboard has not been registered" startup popup (Overlay 4)
        (0x0205C1C0, True): ("pta_skip_kbd_popup", False),           # KbdRegDialog::Update
    }
    patches = {
        # Bypass BCM2070 Bluetooth scan flag in T_0205B228 (matches EUR/loader/loader.S)
        0x0205B24C: ("1", "R[1] = 0; c->n = 0; c->z = 1;"),
        # Save backup load hook right after _foo (0x021019C1) in T_02004CF0
        0x02004D30: ("1", "R[14] = 0x02004D35u; dispatch(c, 0x021019C1u); c->func = 0x02004CF1u; "
                          "{ extern void pta_read_backup(Cpu *); pta_read_backup(c); }"),
        # Save backup write hook at the end of T_020194BA (before bx r3)
        0x02019656: ("1", "{ extern void pta_write_backup(Cpu *); pta_write_backup(c); } R[13] += 16;"),
        # Halt ARM9 in T_02002404 background worker loop when its ring buffer is empty (avoids 100% CPU busy-spin)
        0x0200240E: ("1", "{ uint32_t q = ldr32(R[4] + 0); if (rd8(q + 0xB00u) == rd8(q + 0xB01u)) ds_espera(c, 6); } "
                          "if (--c->ciclos < 0) cpu_tick(c); goto L_02002408;"),
        # Hide the wireless keyboard battery life indicator on the top-right of the bottom screen
        0x020088FE: ("1", "goto L_02008964;"),
        0x02008960: ("1", "goto L_02008964;"),
        0x02008A58: ("1", "goto L_02008A78;"),
        0x020090C6: ("1", "wr8(R[0] + R[3], 0);"),
        # Voice acting filter in T_0201E8F0 (MixSound::Play): Full / Pokemon Names Only / Off
        0x0201E936: ("1", "{ extern int pta_voice_should_skip(uint32_t, uint32_t); "
                          "if (pta_voice_should_skip(ldr32(R[13] + 0), R[0])) goto L_0201E982; } "
                          "R[1] = add_f(c, R[0], 0x00000000u);"),
    }
    entries = [
        (info["arm9_entry"], False),
        (0x0201A5B8, True),  # backupGetBuffer (called from save_pta.c)
    ]
    rc = translate(
        "ARM9", img, entries, hooks, "pta", write=False, parches=patches,
        debiles=set(extra_entries("faltan.txt")) | set(extra)
    )
    # Prune bogus functions discovered by prologos=True inside ARM9 .rodata (>= 0x020A4F14)
    explicit = set(extra_entries("faltan.txt")) | set(extra)
    bogus = [k for k in rc.funcs if k[0] >= 0x020A4F14 and k not in explicit]
    for k in bogus:
        del rc.funcs[k]
    if bogus:
        print(f"  pruned {len(bogus)} bogus .rodata functions (>= 0x020A4F14)")
    if write:
        rc.write(os.path.join(ROOT, "generated", "pta"))
    return rc


def arm7(ext, info):
    with open(os.path.join(ext, "arm7.bin"), "rb") as f:
        arm7_data = f.read()
    ram = info["arm7_ram"]
    img = Image()
    img.add(ram, arm7_data)
    # UZPP ARM7 autoload table at +0x2AC
    lista, fin, datos = struct.unpack_from("<3I", arm7_data, 0x2AC)
    while lista < fin:
        dest, tam, bss = struct.unpack_from("<3I", arm7_data, lista - ram)
        img.add(dest, arm7_data[datos - ram:datos - ram + tam])
        print(f"  ARM7 autoload: {tam} bytes at {dest:08X} (bss {bss})")
        datos += tam
        lista += 12

    hooks = {
        # NitroSDK OS thread context switching (UZPP ARM7)
        (0x037FCC18, False): ("hle_save_context", False),            # OS_SaveContext
        (0x037FCC4C, False): ("hle_load_context", False),            # OS_LoadContext
        (0x037FCBAC, False): ("hle_init_context", False, "antes"),   # OS_InitContext
    }
    entries = [(info["arm7_entry"], False)]
    translate("ARM7", img, entries, hooks, "pta7", prefix="7", armv4=True, debiles=extra_entries("faltan7.txt"))


def main():
    ext = os.path.join(ROOT, "extracted")
    with open(os.path.join(ext, "info.json")) as f:
        info = json.load(f)

    extra = set()
    rc9 = arm9(ext, info, write=False)
    for _ in range(4):
        new_fixed = overlays(ext, info, set(rc9.funcs), rc9.img, write=False) - extra
        if not new_fixed:
            break
        extra |= new_fixed
        print(f"  {len(extra)} fixed ARM9 functions called only from overlays; re-running ARM9 discovery")
        rc9 = arm9(ext, info, extra=extra, write=False)
    rc9.write(os.path.join(ROOT, "generated", "pta"))
    remaining = overlays(ext, info, set(rc9.funcs), rc9.img, write=True)
    if remaining:
        print(f"  (still untranslated fixed targets from overlays: {len(remaining)})")
    arm7(ext, info)


if __name__ == "__main__":
    main()
