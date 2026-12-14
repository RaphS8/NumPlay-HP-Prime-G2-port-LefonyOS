#!/usr/bin/env python3
"""Build, package (.lfapp), and sign Retro-Go, NumPico, and NumView for Lefony OS (HP Prime G2)
with dynamic Lefony API 2/6 NAND file loading (no recompilation needed to add ROMs/carts/media)."""
from __future__ import annotations

import os
import struct
import subprocess
import sys
import zlib
from pathlib import Path

NUMPLAY = Path(os.environ.get("NUMPLAY_ROOT", Path(__file__).resolve().parents[2]))
ROOT = Path(os.environ.get("LEFONY_WORK_DIR", NUMPLAY.parent))
LEFONY_PLAT = Path(__file__).resolve().parent
SDK = Path(os.environ.get("LEFONY_SDK", ROOT / "src" / "lefony" / "sdk"))
OUT_ROOT = NUMPLAY / "out_lefony"

sys.path.insert(0, str(LEFONY_PLAT))
sys.path.insert(0, str(SDK / "tools"))
import build_game as bg  # noqa: E402
import lfapp  # noqa: E402
import signing  # noqa: E402


def write_png_rgb(path: Path, w: int, h: int, rgb: bytes) -> None:
    """Minimal pure-Python RGB PNG writer."""
    def chunk(kind: bytes, payload: bytes) -> bytes:
        return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw.extend(rgb[y * w * 3 : (y + 1) * w * 3])
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    path.write_bytes(data)


def ensure_numview_icon(path: Path) -> None:
    """Create a crisp 55x56 icon for NumView matching NumPlay's icon style."""
    if path.is_file():
        return
    w, h = 55, 56
    buf = bytearray(w * h * 3)
    def put(x: int, y: int, r: int, g: int, b: int) -> None:
        if 0 <= x < w and 0 <= y < h:
            i = (y * w + x) * 3
            buf[i] = r; buf[i + 1] = g; buf[i + 2] = b
    # Deep indigo-slate vertical gradient background with subtle rounded-corner trim
    for y in range(h):
        t = y / (h - 1)
        r = int(42 + (22 - 42) * t)
        g = int(58 + (32 - 58) * t)
        b = int(96 + (54 - 96) * t)
        for x in range(w):
            put(x, y, r, g, b)
    # White photo frame card
    for y in range(8, 42):
        for x in range(7, 48):
            put(x, y, 245, 248, 255)
    # Sky inside photo
    for y in range(11, 36):
        t = (y - 11) / 24.0
        r = int(72 + (140 - 72) * t)
        g = int(162 + (216 - 162) * t)
        b = int(245 + (255 - 245) * t)
        for x in range(10, 45):
            put(x, y, r, g, b)
    # Sun
    for y in range(13, 23):
        for x in range(32, 42):
            if (x - 37) ** 2 + (y - 18) ** 2 <= 18:
                put(x, y, 255, 218, 74)
    # Mountains
    for x in range(10, 45):
        h1 = max(0, 14 - abs(x - 21))
        h2 = max(0, 11 - abs(x - 34))
        top1 = 36 - h1
        top2 = 36 - h2
        for y in range(top2, 36):
            put(x, y, 42, 118, 96)
        for y in range(top1, 36):
            put(x, y, 30, 84, 76)
    # Bottom document lines
    for x in range(11, 44):
        for y in (46, 47):
            put(x, y, 180, 200, 232)
    for x in range(11, 33):
        for y in (50, 51):
            put(x, y, 130, 152, 188)
    write_png_rgb(path, w, h, bytes(buf))


def compile_and_pack(
    app_id: str,
    app_name: str,
    game_dir: Path,
    c_sources: list[Path],
    extra_cflags: list[str],
    icon_src: Path,
    version: str = "1.0.1",
) -> dict:
    print(f"\n=== Building {app_name} ({app_id}) ===")
    out_dir = OUT_ROOT
    obj_dir = out_dir / "obj" / app_id
    obj_dir.mkdir(parents=True, exist_ok=True)

    gcc = bg._tool("arm-none-eabi-gcc")
    objcopy = bg._tool("arm-none-eabi-objcopy")
    size_tool = bg._tool("arm-none-eabi-size")

    arch_flags = [
        "-mcpu=cortex-a7", "-marm", "-mfpu=neon-vfpv4", "-mfloat-abi=hard",
        "-ffunction-sections", "-fdata-sections", "-fno-math-errno",
        "-O2", "-w",
    ]
    common_defs = [
        "-DNP_PORT=1",
        "-DNP_LEFONY=1",
        f'-DNP_APP_ID="{app_id}"',
        f'-DNP_APP_NAME="{app_name}"',
        f"-I{NUMPLAY / 'platform' / 'include'}",
        f"-I{LEFONY_PLAT}",
        f"-I{SDK / 'include'}",
        f"-I{NUMPLAY / 'games' / 'common'}",
    ]
    cflags = [*arch_flags, "-std=gnu11", "-fsingle-precision-constant", *common_defs, *extra_cflags]

    objs: list[str] = []
    # Startup assembly
    start_obj = obj_dir / "a01_start.o"
    bg.run([gcc, *arch_flags, *common_defs, "-c", str(SDK / "lib" / "start.s"), "-o", str(start_obj)], game_dir, "AS  start.s")
    objs.append(str(start_obj))

    all_c = [
        SDK / "lib" / "newlib" / "os.c",
        LEFONY_PLAT / "np_lefony.c",
        NUMPLAY / "platform" / "common" / "eadk_text.c",
        *c_sources,
    ]
    for idx, src in enumerate(all_c, 1):
        obj = obj_dir / f"c{idx:02d}_{src.stem}.o"
        bg.run([gcc, *cflags, "-c", str(src), "-o", str(obj)], game_dir, f"CC  {src.name}")
        objs.append(str(obj))

    raw_elf = out_dir / f"{app_id}.debug.elf"
    stripped_elf = out_dir / f"{app_id}.elf"
    map_file = out_dir / f"{app_id}.map"
    ld_script = LEFONY_PLAT / "foreground_large.ld"
    link_cmd = [
        gcc, "-mcpu=cortex-a7", "-marm", "-mfpu=neon-vfpv4", "-mfloat-abi=hard",
        "-nostartfiles", "-static", f"-T{ld_script}",
        "-Wl,--build-id=none", "-Wl,--gc-sections",
        "-Wl,--defsym=__exidx_start=0", "-Wl,--defsym=__exidx_end=0",
        "-Wl,-z,noexecstack", "-Wl,-z,max-page-size=4096",
        f"-Wl,-Map={map_file}",
        *objs,
        "-Wl,--start-group", "-lc", "-lm", "-lgcc", "-lnosys", "-Wl,--end-group",
        "-o", str(raw_elf),
    ]
    bg.run(link_cmd, game_dir, f"LD  {raw_elf.name}")
    bg.run([objcopy, "--strip-all", str(raw_elf), str(stripped_elf)], game_dir, f"STRIP {stripped_elf.name}")

    sz = subprocess.run([size_tool, str(stripped_elf)], capture_output=True, text=True, check=True).stdout
    print(sz.strip())

    elf_bytes = stripped_elf.read_bytes()
    entry, segments = lfapp.elf_segments(elf_bytes)
    print(f"  ELF OK: entry=0x{entry:08x}, {len(segments)} PT_LOAD segments, file={len(elf_bytes)} B")
    for addr, data, mem, perms in segments:
        kind = "CODE" if perms == 5 else ("DATA" if perms == 6 else "ASSETS")
        limit = 0x200000 if perms == 5 else ((0x102EF000 - 0x10201000) if perms == 6 else 0x600000)
        print(f"    {kind}: vaddr=0x{addr:08x} filesz={len(data)} B memsz={mem} B / {limit} B ({100.0*mem/limit:.1f}%)")

    # API 6 + FileCatalog(128) so LEFONY_FILE_LIST is allowed!
    metadata = {
        "schema": 1,
        "abi": 1,
        "id": app_id,
        "name": app_name,
        "version": version,
        "license": "GPL-3.0-or-later",
        "minimum_api": 6,
        "required_capabilities": 188,  # Back(4)|NamedFiles(8)|Foreground(16)|InputStream(32)|FileCatalog(128)
        "optional_capabilities": 0,
        "data_schema": 0,
    }
    unsigned_pkg = lfapp.pack(metadata, elf_bytes)
    (out_dir / f"{app_id}.lfapp").write_bytes(unsigned_pkg)

    bg.ensure_dev_keys()
    signed_pkg = signing.sign(unsigned_pkg, bg.DEV_PRIVATE)
    signed_path = out_dir / f"{app_id}-signed.lfapp"
    signed_path.write_bytes(signed_pkg)
    signing.verify(signed_pkg, [bg.DEV_PUBLIC])

    signed_icon = bg.build_signed_icon(icon_src, signed_pkg, bg.DEV_PRIVATE)
    icon_out = out_dir / f"{app_id}-icon.lficon"
    icon_out.write_bytes(signed_icon)
    print(f"  SIGNED: {signed_path.name} ({len(signed_pkg)} B) + {icon_out.name} ({len(signed_icon)} B)")
    return {"id": app_id, "signed_path": str(signed_path), "icon_path": str(icon_out)}


def build_retrogo() -> dict:
    d = NUMPLAY / "games" / "retrogo"
    gen_dir = d / "output"
    gen_dir.mkdir(exist_ok=True)
    m68k_tab = gen_dir / "m68k_tab.h"
    if not m68k_tab.is_file():
        subprocess.run([sys.executable, str(d / "tools" / "m68ktab.py"), str(d / "src" / "md" / "m68kops.h"), str(m68k_tab)], check=True)
    L = NUMPLAY / "launcher" / "src"
    gb = [d / "src" / "gb" / f for f in ("cpu.c", "hw.c", "mem.c", "lcdc.c", "rtc.c", "lcd.c", "gb.c")]
    nes = [d / "src" / "nes" / f for f in ("nes6502.c", "nes_ppu.c", "nes_mmc.c", "mmclist.c", "nes_apu.c", "nes.c")]
    nes += sorted((d / "src" / "nes" / "mappers").glob("*.c"))
    sms = [d / "src" / "sms" / f for f in ("z80.c", "sms.c", "coleco_bios.c")]
    gw = [d / "src" / "gw" / f for f in ("gw.c", "gw_state.c", "gw_system.c", "sm510base.c", "sm510core.c", "sm510op.c", "sm511core.c", "sm500core.c", "sm500op.c", "sm5acore.c")]
    md = [d / "src" / "md" / f for f in ("md.c", "md_z80.c", "m68kcpu.c", "gwenesis_bus.c", "gwenesis_io.c", "gwenesis_vdp_mem.c", "gwenesis_vdp_gfx.c")]
    app = [
        d / "src" / "main.c",
        d / "src" / "romtable.c",
        d / "src" / "pack.c",
        LEFONY_PLAT / "roms_lefony.c",
        NUMPLAY / "platform" / "common" / "np_alloc.c",
        L / "gfx.c",
        L / "font_data.c",
        L / "xfont.c",
    ]
    return compile_and_pack(
        "retrogo", "Retro-Go", d,
        gb + nes + sms + gw + md + app,
        ["-DNDEBUG", f"-I{d / 'src'}", f"-I{d / 'src' / 'nes'}", f"-I{gen_dir}", f"-I{L}"],
        d / "src" / "icon.png",
    )


def build_numpico() -> dict:
    d = NUMPLAY / "games" / "numpico"
    L = NUMPLAY / "launcher" / "src"
    lua_files = (
        "lapi", "lauxlib", "lbaselib", "lcode", "lcorolib", "lctype", "ldebug", "ldo",
        "lfunc", "lgc", "linit", "llex", "lmem", "lobject", "lopcodes", "lparser",
        "lpico8lib", "lstate", "lstring", "lstrlib", "ltable", "ltablib", "ltm", "lvm", "lzio",
    )
    srcs = [d / "src" / "femto8" / "lua" / f"{f}.c" for f in lua_files]
    srcs += [
        d / "src" / "femto8" / "p8_lua.c",
        d / "src" / "pico.c",
        d / "src" / "heap.c",
        d / "src" / "main.c",
        d / "src" / "carts.c",
        d / "src" / "cartfile.c",
        d / "src" / "plat_eadk.c",
        LEFONY_PLAT / "carts_lefony.c",
        NUMPLAY / "platform" / "common" / "np_alloc.c",
        L / "gfx.c",
        L / "font_data.c",
        L / "xfont.c",
        L / "inflate.c",
    ]
    return compile_and_pack(
        "numpico", "NumPico", d,
        srcs,
        [
            "-DEPSILON_XL=1", "-DNDEBUG",
            f"-I{L}", f"-I{d / 'src'}", f"-I{d / 'src' / 'femto8'}",
            "-iquote", str(d / "src" / "femto8" / "lua"),
        ],
        d / "src" / "icon.png",
    )


def build_numview() -> dict:
    d = NUMPLAY / "games" / "numview"
    L = NUMPLAY / "launcher" / "src"
    icon_src = d / "src" / "icon.png"
    ensure_numview_icon(icon_src)
    srcs = [
        d / "src" / "main.c",
        d / "src" / "jpeg.c",
        d / "src" / "read_font.c",
        LEFONY_PLAT / "media_lefony.c",
        L / "gfx.c",
        L / "font_data.c",
        L / "xfont.c",
        L / "inflate.c",
    ]
    return compile_and_pack(
        "numview", "NumView", d,
        srcs,
        ["-DNDEBUG", "-DNV_KINDS=7", f"-I{L}", f"-I{d / 'src'}"],
        icon_src,
    )


if __name__ == "__main__":
    results = [build_retrogo(), build_numpico(), build_numview()]
    print("\nALL 3 BUILT SUCCESSFULLY:")
    for r in results:
        print(f"  {r['id']}: {r['signed_path']}")
