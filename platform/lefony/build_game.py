#!/usr/bin/env python3
"""Build, package (.lfapp), and sign any Mason363/NumPlay game for Lefony OS (HP Prime G2)."""
from __future__ import annotations

import argparse
import hashlib
import os
import re
import shlex
import struct
import subprocess
import sys
import zlib
from pathlib import Path

import shutil

NUMPLAY = Path(os.environ.get("NUMPLAY_ROOT", Path(__file__).resolve().parents[2]))
ROOT = Path(os.environ.get("LEFONY_WORK_DIR", NUMPLAY.parent))
SDK = Path(os.environ.get("LEFONY_SDK", ROOT / "src" / "lefony" / "sdk"))


def _find_toolchain_bin() -> Path:
    if os.environ.get("TOOLCHAIN_BIN"):
        return Path(os.environ["TOOLCHAIN_BIN"])
    msys_bin = ROOT / "msys64" / "ucrt64" / "bin"
    if msys_bin.is_dir():
        return msys_bin
    gcc = shutil.which("arm-none-eabi-gcc")
    return Path(gcc).resolve().parent if gcc else Path("")


def _tool(name: str) -> str:
    ext = ".exe" if os.name == "nt" else ""
    if str(TOOLCHAIN_BIN):
        cand = TOOLCHAIN_BIN / f"{name}{ext}"
        if cand.is_file():
            return str(cand)
    return shutil.which(name) or f"{name}{ext}"


def _make_bin() -> str:
    if os.name == "nt":
        cand = MSYS_USR_BIN / "make.exe"
        if cand.is_file():
            return str(cand)
    return shutil.which("make") or "make"


TOOLCHAIN_BIN = _find_toolchain_bin()
MSYS_USR_BIN = Path(os.environ.get("MSYS_USR_BIN", ROOT / "msys64" / "usr" / "bin"))
DEV_KEY_DIR = Path(os.environ.get("LEFONY_APP_KEYS", ROOT / "build" / "app-keys"))
DEV_PRIVATE = DEV_KEY_DIR / "dev-private.pem"
DEV_PUBLIC = DEV_KEY_DIR / "dev-public.pem"

sys.path.insert(0, str(SDK / "tools"))
import lfapp  # noqa: E402
import signing  # noqa: E402


def ensure_openssl_on_path() -> None:
    cur = os.environ.get("PATH", "")
    msys = str(MSYS_USR_BIN)
    if msys.lower() not in cur.lower():
        os.environ["PATH"] = cur + os.pathsep + msys


def parse_makefile_vars(game_dir: Path) -> dict[str, str]:
    """Ask GNU make to print the expanded PORT_* variables for TARGET=lefony."""
    probe = (
        "include Makefile\n"
        "__print_port_vars:\n"
        "\t@echo PORT_ID=$(PORT_ID)\n"
        "\t@echo PORT_NAME=$(PORT_NAME)\n"
        "\t@echo PORT_SRC=$(PORT_SRC)\n"
        "\t@echo PORT_CXX=$(PORT_CXX)\n"
        "\t@echo PORT_ASM=$(PORT_ASM)\n"
        "\t@echo PORT_FLAGS=$(PORT_FLAGS)\n"
        "\t@echo PORT_CXXFLAGS=$(PORT_CXXFLAGS)\n"
        "\t@echo PORT_DEPS=$(PORT_DEPS)\n"
        "\t@echo PORT_FONT=$(PORT_FONT)\n"
        "\t@echo PORT_ICON=$(PORT_ICON)\n"
    )
    probe_path = game_dir / ".lefony_probe.mk"
    probe_path.write_text(probe, encoding="utf-8", newline="\n")
    try:
        env = os.environ.copy()
        env["PATH"] = f"{TOOLCHAIN_BIN}{os.pathsep}{MSYS_USR_BIN}{os.pathsep}{env.get('PATH', '')}"
        res = subprocess.run(
            [_make_bin(), "-f", str(probe_path), "--no-print-directory", "TARGET=lefony", "__print_port_vars"],
            cwd=str(game_dir),
            env=env,
            capture_output=True,
            text=True,
            check=True,
        )
    finally:
        probe_path.unlink(missing_ok=True)
    out: dict[str, str] = {}
    for line in res.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def run(cmd: list[str], cwd: Path, label: str = "") -> None:
    if label:
        print(f"  {label}")
    env = os.environ.copy()
    env["PATH"] = f"{TOOLCHAIN_BIN}{os.pathsep}{env.get('PATH', '')}"
    res = subprocess.run(cmd, cwd=str(cwd), env=env, capture_output=True, text=True)
    if res.returncode != 0:
        print(f"FAILED (rc={res.returncode}): {' '.join(cmd)}", file=sys.stderr)
        if res.stdout:
            print(res.stdout, file=sys.stderr)
        if res.stderr:
            print(res.stderr, file=sys.stderr)
        raise SystemExit(res.returncode)
    if res.stderr.strip():
        # Print warnings concisely
        for line in res.stderr.splitlines()[:12]:
            print(f"    warn: {line}")


def ensure_dev_keys() -> dict:
    ensure_openssl_on_path()
    DEV_KEY_DIR.mkdir(parents=True, exist_ok=True)
    if DEV_PRIVATE.is_file() and DEV_PUBLIC.is_file():
        import hashlib
        fp = hashlib.sha256(signing.public_der(DEV_PUBLIC)).hexdigest()
        return {"private_key": str(DEV_PRIVATE), "public_key": str(DEV_PUBLIC), "fingerprint": fp, "created": False}
    info = signing.keygen(DEV_PRIVATE, DEV_PUBLIC)
    info["created"] = True
    return info


def decode_png_rgb(path: Path) -> tuple[int, int, bytes]:
    """Minimal pure-Python PNG decoder returning (w, h, rgb_bytes) with alpha composited on white."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"Not a PNG: {path}")
    pos = 8
    w = h = bd = ct = 0
    plte = b""
    trns = b""
    idat = bytearray()
    while pos < len(data):
        ln, kind = struct.unpack_from(">I4s", data, pos)
        chunk = data[pos + 8 : pos + 8 + ln]
        pos += 12 + ln
        if kind == b"IHDR":
            w, h, bd, ct, comp, flt, inter = struct.unpack(">IIBBBBB", chunk)
            if comp != 0 or flt != 0 or inter != 0 or bd not in (1, 2, 4, 8):
                raise ValueError(f"Unsupported PNG format in {path}: bd={bd} ct={ct} inter={inter}")
        elif kind == b"PLTE":
            plte = chunk
        elif kind == b"tRNS":
            trns = chunk
        elif kind == b"IDAT":
            idat.extend(chunk)
        elif kind == b"IEND":
            break
    raw = zlib.decompress(bytes(idat))
    ch = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ct]
    bpp = max(1, (ch * bd + 7) // 8)
    stride = (w * ch * bd + 7) // 8
    rows: list[bytearray] = []
    idx = 0
    for y in range(h):
        ftype = raw[idx]
        idx += 1
        row = bytearray(raw[idx : idx + stride])
        idx += stride
        prev = rows[-1] if rows else bytearray(stride)
        if ftype == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif ftype == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif ftype == 3:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[i] = (row[i] + pr) & 0xFF
        elif ftype != 0:
            raise ValueError(f"Unsupported PNG filter {ftype}")
        rows.append(row)

    out = bytearray(w * h * 3)
    for y, row in enumerate(rows):
        for x in range(w):
            if ct == 2:
                r, g, b, a = row[x * 3], row[x * 3 + 1], row[x * 3 + 2], 255
            elif ct == 6:
                r, g, b, a = row[x * 4], row[x * 4 + 1], row[x * 4 + 2], row[x * 4 + 3]
            elif ct == 3:
                if bd == 8:
                    pi = row[x]
                else:
                    ppb = 8 // bd
                    shift = 8 - bd - (x % ppb) * bd
                    pi = (row[x // ppb] >> shift) & ((1 << bd) - 1)
                r, g, b = plte[pi * 3], plte[pi * 3 + 1], plte[pi * 3 + 2]
                a = trns[pi] if pi < len(trns) else 255
            elif ct == 0:
                v = row[x] if bd == 8 else ((row[x // (8 // bd)] >> (8 - bd - (x % (8 // bd)) * bd)) & ((1 << bd) - 1)) * (255 // ((1 << bd) - 1))
                r = g = b = v
                a = 255
            else:
                v, a = row[x * 2], row[x * 2 + 1]
                r = g = b = v
            if a < 255:
                r = (r * a + 255 * (255 - a)) // 255
                g = (g * a + 255 * (255 - a)) // 255
                b = (b * a + 255 * (255 - a)) // 255
            o = (y * w + x) * 3
            out[o] = r
            out[o + 1] = g
            out[o + 2] = b
    return w, h, bytes(out)


def build_signed_icon(png_path: Path, signed_app_bytes: bytes, private_key: Path) -> bytes:
    w, h, rgb = decode_png_rgb(png_path)
    px = bytearray(55 * 56 * 2)
    for y in range(56):
        sy = min(h - 1, (y * h) // 56)
        for x in range(55):
            sx = min(w - 1, (x * w) // 55)
            o = (sy * w + sx) * 3
            r, g, b = rgb[o], rgb[o + 1], rgb[o + 2]
            c = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
            struct.pack_into("<H", px, (y * 55 + x) * 2, c)
    payload = b"LFICON1\0" + hashlib.sha256(signed_app_bytes).digest() + struct.pack("<II", 55, 56) + bytes(16) + bytes(px)
    der = signing.public_der(private_key, private=True)
    header = signing.HEADER.pack(
        signing.MAGIC, 1, len(payload), 1, 0,
        hashlib.sha256(der).digest(), hashlib.sha256(payload).digest(), bytes(8),
    )
    sig = signing.openssl("dgst", "-sha256", "-sign", private_key, data=header)
    return header + sig + payload


def sanitize_app_id(raw_id: str) -> str:
    app_id = raw_id.lower().replace("_", "-")
    app_id = re.sub(r"[^a-z0-9-]", "-", app_id).strip("-")
    if not app_id or not ("a" <= app_id[0] <= "z"):
        app_id = "np-" + app_id
    return app_id[:48]


def build_game(game_slug: str, version: str = "1.0.0", opt: str = "-O2", lto: bool = False) -> dict:
    ensure_openssl_on_path()
    game_dir = NUMPLAY / "games" / game_slug
    if not (game_dir / "Makefile").is_file():
        raise SystemExit(f"No Makefile found in {game_dir}")

    info = parse_makefile_vars(game_dir)
    port_id = info.get("PORT_ID") or game_slug
    app_id = sanitize_app_id(port_id)
    app_name = (info.get("PORT_NAME") or game_slug)[:80]
    port_src = shlex.split(info.get("PORT_SRC", ""))
    port_cxx = shlex.split(info.get("PORT_CXX", ""))
    port_asm = shlex.split(info.get("PORT_ASM", ""))
    port_flags = shlex.split(info.get("PORT_FLAGS", ""))
    fixed_port_flags: list[str] = []
    for fl in port_flags:
        if fl.startswith("-D") and "=" in fl:
            k, v = fl.split("=", 1)
            if not (v.startswith('"') and v.endswith('"')) and (
                k.endswith("_BIN")
                or k.endswith("_XFONT")
                or (game_dir / v).is_file()
                or v.endswith((".bin", ".dat", ".h"))
            ):
                fl = f'{k}="{v}"'
        fixed_port_flags.append(fl)
    port_flags = fixed_port_flags
    port_cxxflags = shlex.split(info.get("PORT_CXXFLAGS", ""))
    port_deps = shlex.split(info.get("PORT_DEPS", ""))
    port_font = info.get("PORT_FONT") or str(NUMPLAY / "launcher" / "src" / "font_data.c")

    if not port_src and not port_cxx:
        raise ValueError(f"{game_slug}: no PORT_SRC/PORT_CXX (not a port.mk game)")
    print(f"=== Building {app_name} (id={app_id}, slug={game_slug}, opt={opt}) ===")

    # Build any generated PORT_DEPS first via make
    if port_deps:
        env = os.environ.copy()
        env["PATH"] = f"{TOOLCHAIN_BIN}{os.pathsep}{MSYS_USR_BIN}{os.pathsep}{env.get('PATH', '')}"
        subprocess.run(
            [_make_bin(), "--no-print-directory", *port_deps],
            cwd=str(game_dir),
            env=env,
            check=True,
        )

    out_dir = NUMPLAY / "build" / "lefony" / app_id
    obj_dir = out_dir / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)

    gcc = _tool("arm-none-eabi-gcc")
    gxx = _tool("arm-none-eabi-g++")
    objcopy = _tool("arm-none-eabi-objcopy")
    size_tool = _tool("arm-none-eabi-size")

    arch_flags = [
        "-mcpu=cortex-a7",
        "-marm",
        "-mfpu=neon-vfpv4",
        "-mfloat-abi=hard",
        opt,
        "-fno-pic",
        "-fno-pie",
        "-ffunction-sections",
        "-fdata-sections",
        "-fno-unwind-tables",
        "-fno-asynchronous-unwind-tables",
        "-fno-math-errno",
        "-fno-ident",
        "-Wall",
        "-Wno-unused-parameter",
        "-Wno-unused-function",
    ]
    if lto:
        arch_flags.extend(["-flto", "-ffat-lto-objects"])
    common_defs = [
        "-DNP_PORT=1",
        "-DNP_SOFT_FLOAT=0",
        f'-DNP_APP_ID="{app_id}"',
        f'-DNP_APP_NAME="{app_name}"',
        f"-I{NUMPLAY / 'platform' / 'include'}",
        f"-I{SDK / 'include'}",
        f"-I{NUMPLAY / 'games' / 'common'}",
    ]
    cflags = [*arch_flags, "-std=gnu11", "-fsingle-precision-constant", *common_defs, *port_flags]
    cxxflags = [
        *arch_flags,
        "-std=gnu++11",
        "-fno-exceptions",
        "-fno-rtti",
        "-fno-threadsafe-statics",
        *common_defs,
        *port_flags,
        *port_cxxflags,
    ]

    # Collect runtime + platform + common + game sources
    c_sources: list[Path] = [
        SDK / "lib" / "newlib" / "os.c",
        NUMPLAY / "platform" / "lefony" / "np_lefony.c",
        NUMPLAY / "platform" / "common" / "eadk_text.c",
        Path(port_font) if Path(port_font).is_absolute() else (game_dir / port_font),
    ]
    if any(s.endswith("launcher/src/gfx.c") for s in port_src):
        c_sources.append(NUMPLAY / "platform" / "common" / "np_alloc.c")
    if port_cxx:
        c_sources.append(NUMPLAY / "platform" / "common" / "np_cxx_rt.c")
    for s in port_src:
        c_sources.append(Path(s) if Path(s).is_absolute() else (game_dir / s))

    asm_sources: list[Path] = [SDK / "lib" / "start.s"]
    for s in port_asm:
        asm_sources.append(Path(s) if Path(s).is_absolute() else (game_dir / s))

    cxx_sources: list[Path] = [
        Path(s) if Path(s).is_absolute() else (game_dir / s) for s in port_cxx
    ]

    objs: list[str] = []
    idx = 0

    for src in asm_sources:
        idx += 1
        obj = obj_dir / f"a{idx:02d}_{src.stem}.o"
        cmd = [gcc, *arch_flags, *common_defs, *port_flags, "-c", str(src), "-o", str(obj)]
        run(cmd, game_dir, f"AS  {src.name}")
        objs.append(str(obj))

    for src in c_sources:
        idx += 1
        obj = obj_dir / f"c{idx:02d}_{src.stem}.o"
        # Never compile newlib/os.c or np_lefony.c with -flto so libc.a can always resolve _sbrk/_kill/_getpid/_isatty
        flags = [f for f in cflags if f not in ("-flto", "-ffat-lto-objects")] if src.name in ("os.c", "np_lefony.c") else cflags
        cmd = [gcc, *flags, "-c", str(src), "-o", str(obj)]
        run(cmd, game_dir, f"CC  {src.name}")
        objs.append(str(obj))

    for src in cxx_sources:
        idx += 1
        obj = obj_dir / f"x{idx:02d}_{src.stem}.o"
        cmd = [gxx, *cxxflags, "-c", str(src), "-o", str(obj)]
        run(cmd, game_dir, f"CXX {src.name}")
        objs.append(str(obj))

    raw_elf = out_dir / f"{app_id}.debug.elf"
    stripped_elf = out_dir / f"{app_id}.elf"
    map_file = out_dir / f"{app_id}.map"

    ld_script = NUMPLAY / "platform" / "lefony" / "foreground_large.ld"
    link_cmd = [
        gcc,
        "-mcpu=cortex-a7",
        "-marm",
        "-mfpu=neon-vfpv4",
        "-mfloat-abi=hard",
        "-nostartfiles",
        "-static",
        f"-T{ld_script}",
        "-Wl,--build-id=none",
        "-Wl,--gc-sections",
        "-Wl,--defsym=__exidx_start=0",
        "-Wl,--defsym=__exidx_end=0",
        "-Wl,-z,noexecstack",
        "-Wl,-z,max-page-size=4096",
        f"-Wl,-Map={map_file}",
        *(["-flto", opt] if lto else []),
        *objs,
        "-Wl,--start-group",
        "-lc",
        "-lm",
        "-lgcc",
        "-lnosys",
        "-Wl,--end-group",
        "-o",
        str(raw_elf),
    ]
    run(link_cmd, game_dir, f"LD  {raw_elf.name}")
    run([objcopy, "--strip-all", str(raw_elf), str(stripped_elf)], game_dir, f"STRIP {stripped_elf.name}")

    # Inspect size
    sz = subprocess.run([size_tool, str(stripped_elf)], capture_output=True, text=True, check=True).stdout
    print(sz.strip())

    # Validate ELF segments with Lefony's official validator
    elf_bytes = stripped_elf.read_bytes()
    entry, segments = lfapp.elf_segments(elf_bytes)
    print(f"  ELF OK: entry=0x{entry:08x}, {len(segments)} PT_LOAD segments, file={len(elf_bytes)} B")
    for addr, data, mem, perms in segments:
        kind = "CODE" if perms == 5 else ("DATA" if perms == 6 else "ASSETS")
        limit = 0x200000 if perms == 5 else ((0x102EF000 - 0x10201000) if perms == 6 else 0x600000)
        print(f"    {kind}: vaddr=0x{addr:08x} filesz={len(data)} B memsz={mem} B / {limit} B ({100.0*mem/limit:.1f}%)")

    # Pack LFAPP0
    metadata = {
        "schema": 1,
        "abi": 1,
        "id": app_id,
        "name": app_name,
        "version": version,
        "license": "GPL-3.0-or-later",
        "minimum_api": 4,
        "required_capabilities": 60,  # Back(4) | NamedFiles(8) | Foreground(16) | InputStream(32)
        "optional_capabilities": 0,
        "data_schema": 0,
    }
    unsigned_pkg = lfapp.pack(metadata, elf_bytes)
    unsigned_path = out_dir / f"{app_id}.lfapp"
    unsigned_path.write_bytes(unsigned_pkg)

    # Ensure dev keypair & sign -> LFAPP1
    key_info = ensure_dev_keys()
    if key_info["created"]:
        print(f"  Generated NEW developer signing key: {DEV_PUBLIC} (fp={key_info['fingerprint']})")
    else:
        print(f"  Using developer signing key: {DEV_PUBLIC} (fp={key_info['fingerprint']})")

    signed_pkg = signing.sign(unsigned_pkg, DEV_PRIVATE)
    signed_path = out_dir / f"{app_id}-signed.lfapp"
    signed_path.write_bytes(signed_pkg)
    verified_meta, _ = signing.verify(signed_pkg, [DEV_PUBLIC])
    print(f"  SIGNED & VERIFIED: {signed_path} ({len(signed_pkg)} B) -> {verified_meta['name']} v{verified_meta['version']}")

    icon_rel = info.get("PORT_ICON") or ("src/icon.png" if (game_dir / "src/icon.png").is_file() else "assets/icon.png")
    icon_src = Path(icon_rel) if Path(icon_rel).is_absolute() else (game_dir / icon_rel)
    icon_path_str = None
    if icon_src.is_file():
        try:
            signed_icon = build_signed_icon(icon_src, signed_pkg, DEV_PRIVATE)
            icon_out = out_dir / f"{app_id}-icon.lficon"
            icon_out.write_bytes(signed_icon)
            icon_path_str = str(icon_out)
            print(f"  SIGNED ICON: {icon_out} ({len(signed_icon)} B from {icon_src.name})")
        except Exception as exc:
            print(f"  warn: icon build skipped ({exc})")

    return {
        "id": app_id,
        "name": app_name,
        "version": version,
        "elf_bytes": len(elf_bytes),
        "signed_bytes": len(signed_pkg),
        "signed_path": str(signed_path),
        "icon_path": icon_path_str,
        "fingerprint": key_info["fingerprint"],
    }


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("games", nargs="+", help="Game directory names under numplay/games/")
    p.add_argument("--version", default="1.0.0")
    p.add_argument("--opt", default="-O2", choices=["-O2", "-O3", "-Os"])
    p.add_argument("--lto", action="store_true")
    args = p.parse_args()
    for g in args.games:
        build_game(g, version=args.version, opt=args.opt, lto=args.lto)


if __name__ == "__main__":
    main()
