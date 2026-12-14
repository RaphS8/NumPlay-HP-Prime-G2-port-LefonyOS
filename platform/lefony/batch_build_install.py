#!/usr/bin/env python3
"""Parallel batch builder and USB batch installer for all Mason363/NumPlay games on Lefony OS."""
from __future__ import annotations

import argparse
import concurrent.futures
import json
import subprocess
import sys
import time
from pathlib import Path

import os

NUMPLAY = Path(os.environ.get("NUMPLAY_ROOT", Path(__file__).resolve().parents[2]))
ROOT = Path(os.environ.get("LEFONY_WORK_DIR", NUMPLAY.parent))
BUILD_GAME = NUMPLAY / "platform" / "lefony" / "build_game.py"
OUT_ROOT = NUMPLAY / "build" / "lefony"
MANIFEST_OUT = OUT_ROOT / "batch_results.json"

sys.path.insert(0, str(Path(os.environ.get("LEFONY_TOOLS_DIR", ROOT))))
sys.path.insert(0, str(ROOT / "tools"))
import lefony_app_tool as lat  # noqa: E402


def list_games_ranked() -> list[dict]:
    games_json = json.loads((NUMPLAY / "games" / "games.json").read_text(encoding="utf-8"))
    by_id = {g["id"]: g for g in games_json}
    result = []
    for d in sorted((NUMPLAY / "games").iterdir()):
        if not d.is_dir() or not (d / "Makefile").is_file():
            continue
        meta = by_id.get(d.name, {})
        result.append({
            "slug": d.name,
            "title": meta.get("title", d.name),
            "rank": meta.get("rank", 999),
        })
    result.sort(key=lambda x: (x["rank"], x["slug"]))
    return result


def build_one(game: dict, version: str = "1.0.1") -> dict:
    slug = game["slug"]
    t0 = time.monotonic()
    attempts = [("-O2", False), ("-Os", False), ("-Os", True)]
    for i, (opt, lto) in enumerate(attempts):
        cmd = [sys.executable, str(BUILD_GAME), slug, "--version", version, f"--opt={opt}"]
        if lto:
            cmd.append("--lto")
        res = subprocess.run(cmd, capture_output=True, text=True)
        if res.returncode == 0:
            # Find signed package path from output
            signed = None
            icon = None
            signed_bytes = 0
            for line in res.stdout.splitlines():
                if "SIGNED & VERIFIED:" in line:
                    part = line.split("SIGNED & VERIFIED:", 1)[1].strip()
                    p_str = part.split(" (", 1)[0].strip()
                    signed = Path(p_str)
                    if signed.is_file():
                        signed_bytes = signed.stat().st_size
                elif "SIGNED ICON:" in line:
                    part = line.split("SIGNED ICON:", 1)[1].strip()
                    p_str = part.split(" (", 1)[0].strip()
                    icon = Path(p_str)
            return {
                **game,
                "status": "ok",
                "version": version,
                "opt": f"{opt}+lto" if lto else opt,
                "signed_path": str(signed) if signed else None,
                "icon_path": str(icon) if icon else None,
                "bytes": signed_bytes,
                "elapsed": round(time.monotonic() - t0, 1),
            }
        err_tail = "\n".join((res.stderr or res.stdout).splitlines()[-6:])
        # Retry with -Os / -Os+lto only if it looked like a code-size overflow
        if i + 1 < len(attempts) and ("exceeds reservation" in err_tail or "outside app reservation" in err_tail):
            continue
        return {
            **game,
            "status": "fail",
            "opt": f"{opt}+lto" if lto else opt,
            "error": err_tail,
            "elapsed": round(time.monotonic() - t0, 1),
        }
    return {**game, "status": "fail", "error": "unknown", "elapsed": round(time.monotonic() - t0, 1)}


def do_build(workers: int, retry_failed: bool = False, version: str = "1.0.1") -> list[dict]:
    games = list_games_ranked()
    kept_ok: list[dict] = []
    if retry_failed and MANIFEST_OUT.is_file():
        prev = json.loads(MANIFEST_OUT.read_text(encoding="utf-8"))
        ok_slugs = {r["slug"] for r in prev if r.get("status") == "ok" and r.get("version") == version}
        kept_ok = [r for r in prev if r.get("status") == "ok" and r.get("version") == version]
        games = [g for g in games if g["slug"] not in ok_slugs]
        print(f"Retrying {len(games)} NumPlay games (keeping {len(kept_ok)} built v{version}) using {workers} workers...", flush=True)
    else:
        print(f"Batch-building {len(games)} NumPlay games v{version} using {workers} workers...", flush=True)
    # Ensure developer keys exist before parallel workers start (avoid race in keygen)
    sys.path.insert(0, str(NUMPLAY / "platform" / "lefony"))
    import build_game as bg
    bg.ensure_dev_keys()

    results: list[dict] = list(kept_ok)
    t0 = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        fut_map = {ex.submit(build_one, g, version): g for g in games}
        done = 0
        for fut in concurrent.futures.as_completed(fut_map):
            r = fut.result()
            results.append(r)
            done += 1
            tag = "OK  " if r["status"] == "ok" else "SKIP"
            extra = f"{r['bytes']//1024} KiB ({r['opt']})" if r["status"] == "ok" else r["error"].splitlines()[-1][:70]
            print(f"[{done:2d}/{len(games)}] {tag} {r['slug']:18s} {extra}", flush=True)

    results.sort(key=lambda x: (x["rank"], x["slug"]))
    OUT_ROOT.mkdir(parents=True, exist_ok=True)
    MANIFEST_OUT.write_text(json.dumps(results, indent=2), encoding="utf-8")

    ok = [r for r in results if r["status"] == "ok"]
    fail = [r for r in results if r["status"] != "ok"]
    total_mb = sum(r["bytes"] for r in ok) / (1024 * 1024)
    print(f"\n=== BUILD SUMMARY ({time.monotonic() - t0:.1f}s) ===", flush=True)
    print(f"Built OK : {len(ok)}/{len(results)} games ({total_mb:.2f} MiB total)", flush=True)
    print(f"Skipped  : {len(fail)}", flush=True)
    return results


def upload_icon(app, icon_path: Path) -> str:
    icon_bytes = icon_path.read_bytes()
    app.write(0x63, argument=len(icon_bytes))
    for off in range(0, len(icon_bytes), 512):
        app.write(0x64, icon_bytes[off : off + 512], off)
    app.write(0x6C)
    ist = app.wait()
    return " +icon" if ist["state"] == 6 else f" (icon err {ist['error']})"


def do_install(results: list[dict], skip_existing: bool = True, version: str = "1.0.1") -> None:
    lat.ensure_openssl_on_path()
    pub = lat.DEFAULT_DEV_PUB
    ok_games = [r for r in results if r["status"] == "ok" and r.get("signed_path")]

    def open_session():
        usb = lat.WinUSBTransport()
        app, _ = lat.make_clients(usb)
        st = app.status()
        if st["state"] == 7:
            app.write(0x60)
            st = app.wait()
        return usb, app

    usb, app = open_session()
    try:
        existing = {e["id"]: e for e in app.catalog()}
        has_icon = {}
        for slot_i, e in enumerate(app.catalog()):
            try:
                ih = app.read(0x6D, 32, slot_i)
                has_icon[e["id"]] = any(b != 0 for b in ih)
            except Exception:
                has_icon[e["id"]] = False
        sp = app.space()
        print(f"Connected: {len(existing)} installed ({sum(has_icon.values())} icons), {sp['available_bytes']/(1024*1024):.2f} MiB free", flush=True)

        installed = 0
        skipped = 0
        failed = []
        for idx, g in enumerate(ok_games, 1):
            pkg_path = Path(g["signed_path"])
            app_id = pkg_path.parent.name
            icon_file = Path(g["icon_path"]) if g.get("icon_path") and Path(g["icon_path"]).is_file() else None
            if skip_existing and app_id in existing and existing[app_id].get("version") == g.get("version", version):
                skipped += 1
                continue
            pkg = pkg_path.read_bytes()
            t0 = time.monotonic()
            ok_flag = False
            last_exc = None
            for attempt in range(3):
                try:
                    if attempt > 0:
                        try:
                            usb.close()
                        except Exception:
                            pass
                        time.sleep(0.6)
                        usb, app = open_session()
                        existing = {e["id"]: e for e in app.catalog()}
                        if app_id in existing and existing[app_id].get("version") == g.get("version", version):
                            icon_note = upload_icon(app, icon_file) if (icon_file and not has_icon.get(app_id)) else ""
                            installed += 1
                            print(
                                f"[{idx:2d}/{len(ok_games)}] VERIFIED {existing[app_id]['name']} ({app_id}, "
                                f"{len(pkg)//1024} KiB{icon_note}) after reconnect",
                                flush=True,
                            )
                            ok_flag = True
                            break
                    entry = app.install(pkg, [pub])
                    icon_note = upload_icon(app, icon_file) if (icon_file and not has_icon.get(app_id)) else ""
                    installed += 1
                    print(
                        f"[{idx:2d}/{len(ok_games)}] INSTALLED {entry['name']} ({entry['id']}, "
                        f"{len(pkg)//1024} KiB{icon_note}) in {time.monotonic()-t0:.1f}s",
                        flush=True,
                    )
                    ok_flag = True
                    time.sleep(0.15)
                    break
                except Exception as exc:
                    last_exc = exc
                    try:
                        if app.status()["state"] == 7:
                            app.write(0x60)
                            app.wait()
                    except Exception:
                        pass
            if not ok_flag:
                print(f"[{idx:2d}/{len(ok_games)}] FAIL {app_id}: {last_exc}", flush=True)
                failed.append((app_id, str(last_exc)))
        # Final reconnect-safe summary
        try:
            sp2 = app.space()
            cat = app.catalog()
        except Exception:
            try:
                usb.close()
            except Exception:
                pass
            time.sleep(0.5)
            usb, app = open_session()
            sp2 = app.space()
            cat = app.catalog()
        print(
            f"\n=== INSTALL SUMMARY ===\n"
            f"Installed: {installed}, Already present: {skipped}, Failed: {len(failed)}\n"
            f"Total apps on calculator: {len(cat)}, Free space: {sp2['available_bytes']/(1024*1024):.2f} MiB",
            flush=True,
        )
    finally:
        try:
            usb.close()
        except Exception:
            pass


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--build-only", action="store_true")
    p.add_argument("--install-only", action="store_true")
    p.add_argument("--retry-failed", action="store_true")
    p.add_argument("--version", default="1.0.1")
    p.add_argument("--workers", type=int, default=8)
    args = p.parse_args()
    if args.install_only:
        results = json.loads(MANIFEST_OUT.read_text(encoding="utf-8"))
        do_install(results, version=args.version)
    elif args.build_only:
        do_build(args.workers, retry_failed=args.retry_failed, version=args.version)
    else:
        results = do_build(args.workers, retry_failed=args.retry_failed, version=args.version)
        do_install(results, version=args.version)


if __name__ == "__main__":
    main()
