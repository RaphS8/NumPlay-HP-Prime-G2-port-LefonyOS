# NumPlay Platform Backend for HP Prime G2 (Lefony OS)

A drop-in `platform/lefony/` port for **[Mason363/NumPlay](https://github.com/Mason363/NumPlay)** targeting the **HP Prime G2** running **Lefony OS** (ARMv7 Cortex-A7 hard-float, 320×240 RGB565).

Built strictly on top of NumPlay's existing `NP_PORT` / `eadk.h` / `np_port.h` abstraction — **zero game logic modified**:
- **79 / 81 NumPlay games** compile and run natively in ARMv7 hard-float (`-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard`), including *Hollow Knight*, *Celeste*, *Doom*, *Subway Surfers*, *Snow Rider 3D*, *Temple Run*, *Jetpack Joyride*, *Balatro*, *Undertale*, *Deltarune*, *Angry Birds*, *Champion Island*, *Plants vs. Zombies*, *Kingdom Rush*, *FNAF 1–4 / World*, *Moto X3M*, *PolyTrack*, *NumDrive*, *NumDash*, *NumBlocks*, *NumPowder*, etc.
- **3 dynamic emulators / viewers** (*Retro-Go* GB/GBC/NES/SMS/G&W/MD, *NumPico* PICO-8, *NumView* media viewer) with runtime NAND file loading over USB (no recompilation needed to add ROMs, carts, or media).

> **Credits:** All games, engines, artwork, and the `NP_PORT` multi-calculator architecture are created by **Mason363** and the NumPlay contributors.

---

## Architecture (`platform/lefony/`)

```text
platform/lefony/
├── np_lefony.c             # EADK + np_port backend over Lefony ABI 1 + API 2/3/4 + service 9
├── foreground_large.ld     # Linker script: 2 MiB CODE, 952 KiB DATA (+ _heap_start.._heap_end), 6 MiB RO ASSETS
├── lf_fs.h                 # Lightweight Lefony API 2/6 file listing & streaming helper
├── roms_lefony.c           # Dynamic ROM loader for Retro-Go (lists/loads .gb/.gbc/.nes/.sms/.md/.gw from NAND)
├── carts_lefony.c          # Dynamic cart loader for NumPico (lists/loads .p8/.p8.png from NAND)
├── media_lefony.c          # Dynamic media loader for NumView (loads media.nv from NAND)
├── build_game.py           # Reads PORT_* from any game's Makefile -> builds, packs & signs .lfapp + .lficon
├── batch_build_install.py  # Parallel batch builder (79 games) + resumable USB installer
└── build_emulators.py      # Builds & signs Retro-Go, NumPico, and NumView with API 6 file catalog capability
```

### Key Features of `np_lefony.c`
- **320×240 RGB565 shadow framebuffer** allocated on Lefony's 8 MiB foreground heap, with dirty-rectangle tracking and tearing-free presentation via `LEFONY_PIXELS_SERVICE`.
- **Full simultaneous multi-key input** via Lefony API 4 `LEFONY_INPUT_STREAM_SERVICE` + service 9 (`Back`/`Esc` opt-in while `Home` stays OS-owned).
- **Toggleable FPS counter** in every game: press **`Help`** at any time to toggle the top-right FPS pill.
- **Coalesced & deduplicated durable saves (`numplay.sav`)**: FNV-1a deduplication + 250 ms debounce / 2 s cooldown eliminates multi-write bursts while guaranteeing immediate flush on exit (`np_end()` / `lefony_event()`).
- **Full `_heap_start.._heap_end` (~850–930 KiB)** provided by `foreground_large.ld` across the remaining mapped RW data region (`0x10201000..0x102ef000`), fixing games that inspect linker heap bounds directly (*Subway Surfers*, *Snow Rider 3D*, *Temple Run*, *Champion Island*, *NumPowder*, *Angry Birds*, *Mr Bullet*, *Ragdoll Archers*, *Hollow Knight*).

---

## Requirements

- A clone of **[Mason363/NumPlay](https://github.com/Mason363/NumPlay)**.
- **Lefony SDK** (`src/lefony/sdk` from the Lefony source tree) + `arm-none-eabi-gcc` + `make` + `openssl` + Python 3.10+.
- **HP Prime G2 running Lefony OS**:
  - Small games (< 1 MiB) work on stock Lefony OS.
  - Large asset games (*Hollow Knight*, *Celeste*, *Subway Surfers*, *Doom*, *FNAF*, etc.) and fast non-blocking saves require the companion **[Lefony-Prime-G2-128OOB](https://github.com/RaphS8/Lefony-Prime-G2-128OOB)** patches (2 MiB code, 6 MiB `.rodata` assets, 128 MiB app storage, and the `AppDocumentStore` fast-save fix).

---

## How to Build

1. Clone `Mason363/NumPlay` and copy `platform/lefony/` into `NumPlay/platform/lefony/`.
2. (Optional, for **NumView** dynamic USB loading) Apply `patches/numview-lefony.patch` inside `NumPlay/`:
   ```bash
   git -C /path/to/NumPlay apply /path/to/patches/numview-lefony.patch
   ```
3. Point the environment variables to your local Lefony SDK and signing key directory (keys are auto-generated locally on first run — **never commit private keys**):
   ```bash
   export NUMPLAY_ROOT=/path/to/NumPlay
   export LEFONY_SDK=/path/to/lefony/sdk
   export LEFONY_APP_KEYS=/path/to/your/app-keys
   ```
4. Build a single game, all 79 games, or the 3 emulators:
   ```bash
   # Single game
   python3 platform/lefony/build_game.py subway --version 1.0.1

   # All 79 port.mk games in parallel
   python3 platform/lefony/batch_build_install.py --build-only --workers 8 --version 1.0.1

   # Retro-Go, NumPico, and NumView
   python3 platform/lefony/build_emulators.py
   ```
5. To install over USB on Windows (using `lefony_app_tool.py` from [RaphS8/Lefony-Prime-G2-128OOB](https://github.com/RaphS8/Lefony-Prime-G2-128OOB)):
   ```bash
   export LEFONY_TOOLS_DIR=/path/to/lefony-prime-g2-128oob/tools
   python3 platform/lefony/batch_build_install.py --install-only --version 1.0.1
   ```
   To push ROMs/carts/media to Retro-Go / NumPico / NumView without recompiling:
   ```bash
   python3 lefony_files_tool.py push retrogo /path/to/game.gbc
   ```

---

## License

Licensed under the **GNU General Public License** (see [LICENSE](LICENSE)), matching [Mason363/NumPlay](https://github.com/Mason363/NumPlay). No copyrighted ROMs, private signing keys, or proprietary calculator firmware are included.
