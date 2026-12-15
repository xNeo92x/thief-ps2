# Thief Gold on PlayStation 2: analysis, optimizations and verification

Status: **`thief.elf` builds and links with the ps2dev v2.0.0 toolchain
(GCC 15.2.0), but it has not been run yet, on hardware or in an emulator.**
Analysis, the flat-lightmap optimization, the GS render backend and the PS2
platform services (P3) are in. Mission scripts (P4) are still missing, so
missions will load but scripted objects will not act. This file explains
what the data says, what changed in the engine, what remains, and how to
measure it.

## 1. "Static recomp" vs. source port

This repository is the Dark Engine source, so the engine is **ported** rather
than recompiled from `THIEF.EXE`: it is cross-compiled for the EE (MIPS R5900)
with a PS2 platform layer. Static recompilation still applies to one part of
the game, the mission script modules (`GEN.OSM`, `CONVICT.OSM`,
`MISS*.OSM`, about 1.2 MB each). These are 32-bit x86 PE DLLs. On x64 the
engine runs them through an IA-32 interpreter (`tools/osm32_*`). On a
294 MHz EE an interpreter costs 30–100× native speed, so the PS2 plan
translates them offline, x86 → C → EE. Section 4, item P4 covers this.

## 2. Measured data (your Thief Gold install)

Run these commands to reproduce the numbers. Neither tool copies any game
data. They only print statistics.

```
python tools/ps2/analyze_missions.py "<thief_gold>" -o mission_report.json
python tools/ps2/analyze_assets.py   "<thief_gold>" -o asset_report.json
```

Snapshot (full table in `tools/ps2/mission_report.txt`):

| | range across the 17 missions |
|---|---|
| world cells / rendered polys | 1.1k–6.0k / 6k–31k |
| world triangles (whole level) | 17k–86k |
| static lightmap texels (8-bit mono, WR 0.23) | 266 KB–1.45 MB |
| animated-light lightmap layers | 22 KB–1.56 MB (up to 59% of all lightmap data: MISS7, MISS4, miss12) |
| polys whose lightmap is **flat** (spread ≤ 2/255) | 29–65% |
| additionally reproducible by 4-corner Gouraud | 8–14% |
| **flat and not animated, which the engine now skips** | **20–47%** |

Assets:

* World textures (`fam.crf`): 1,439 images, all 8-bit palettized PCX. That is
  20.4 MB as PSMT8 (27 MB with mip chains) against 76 MB as RGBA32. Each
  mission references 49–176 of them.
* Object/mesh textures: 1,249 images, 15 MB PSMT8.
* Interface/books: 640×480 full-screen PCX images. They are non-power-of-two
  and need padding to 1024×512 on the GS unless they are split into tiles.
* Sound: 4,533 WAVs, 3h59m in total. 87% are already IMA-ADPCM 4-bit, which
  converts nearly 1:1 to SPU-ADPCM (157 MB on disc, 162 MB SPU-ADPCM). SPU2 RAM
  is 2 MB, so sounds must be streamed from DVD.
* Movies: 24 AVIs, 409 MB.

## 3. PS2 budgets and the bottlenecks they expose

| resource | PS2 | Thief Gold pressure |
|---|---|---|
| EE RAM | 32 MB (about 26 MB usable) | ~10 MB mission DB, plus motions (14 MB on disc), objects, textures, and code (~6 MB) |
| GS VRAM | 4 MB | 640×448 double-buffered framebuffer plus Z-buffer use about 2.6 MB, leaving about 1.4 MB for textures |
| texture upload (GIF PATH3) | about 150 MB/s in practice, or about 2.5 MB per frame at 60 Hz | the PC path rebuilds and uploads lightmap pages every frame they change |
| EE FPU | single precision only | doubles are soft-float (see below) |
| SPU2 | 2 MB, 48 voices | 157 MB of sound |
| IOP/DVD | about 3–4 MB/s per seek-heavy stream | sound, movie and level streaming share one drive |

Bottlenecks, ranked:

1. **Lightmap traffic and passes.** Every lit world polygon needs a lightmap
   cache slot, CPU combination of its animated layers, an upload, and a
   second texture stage. That is 2× the fill rate and the main source of
   VRAM churn. This dominates GS time.
2. **Texture working set larger than VRAM.** A mission's 80–180 textures
   plus lightmaps do not fit in about 1.4 MB, so they must be streamed each
   frame by visible set.
3. **x86 script interpreter** (if it were used as-is).
4. **Double precision on the EE.** `grep` finds `double` in hot code:
   `src/portal` 59, `libsrc/lgd3d` 34, `src/render` 27, `src/ai` 22, and
   `libsrc/matrix` 242 (its `mxd_` variant). Every one in a per-frame path
   costs a soft-float call.
5. **Sound and movie volume** versus disc throughput and SPU RAM.

## 4. Optimizations

### Implemented (in this tree)

**O1. Flat-lightmap fast path** (`src/portal/ptflatlm.[ch]`,
`ptdrawhw.c`, `portdraw.c`, `src/sim/wrloop.cpp`)

* At mission load, each static lightmap is classified once. If all texels are
  grey and within 2/255 of each other, and the polygon has no animated-light
  layer, the polygon is marked flat. A per-cell table stores the level.
* At draw time, a flat polygon is drawn in a single Gouraud pass (texel ×
  level/255) with no lightmap cache slot, no texture upload and no second
  stage. The Vulkan shader computes `vertexColor * tex0 * tex1`, so the result
  matches the two-stage path within 1/255.
* Dynamic effects are preserved. If a dynamic light touches the polygon
  (`dynamic_light != NULL`: flares, fire arrows), or it carries any animated
  layer, it takes the normal path for that frame.
* Toggle with the config entry `flat_lightmaps 0|1` (default 1). This lets
  A/B tests run on the same build.
* Expected effect: 20–47% fewer lightmap draws, cache slots and uploads, plus
  the same share of second-pass fill rate on PS2. The change is
  platform-neutral, so PC builds benefit too.

**O2. Render benchmark log** (`src/portal/ptbench.[ch]`)

* The config entry `render_bench <path>` writes one CSV row per frame:
  frame time in µs, camera cell, lightmap draws and flat draws.
* On the EE the timer is the COUNT register. On hosts it is
  `std::chrono::steady_clock`. The format is identical everywhere.
* `tools/ps2/bench_compare.py` diffs two logs (mean, p50, p95 and p99 frame
  times, plus the share of frames over 16.7 ms and 33.3 ms).

**O3. PS2 toolchain scaffold** (`cmake/ps2.toolchain.cmake`). Uses
`-fsingle-precision-constant -Wdouble-promotion` so remaining double use is
surfaced as warnings, and `-G0`.

All changed files pass an MSVC x86 compile check in SHIP and DEBUG
configurations. **They have not been linked or run.** No full build has been
done yet, so O1 still needs a visual check in game (section 5).

### Planned: offline baking (tools exist for measuring, not for emitting yet)

* **B1. Gouraud-bake near-linear lightmaps** (another 8–14% of polys). This is
  exact only for quads aligned with the lightmap axes, so it should be done
  offline with a per-polygon error check. The analyzer's `bilinear` class
  already measures it.
* **B2. Lightmap atlas by portal locality.** Pack each cell's remaining
  lightmaps into 256×256 PSMT8 pages, ordered so that the cells in a visible
  set share pages. Store animated layers as PSMT4 masks (half the size), and
  combine them on the EE with 128-bit MMI (`paddusb`, 16 texels per
  instruction) only when an animated light's intensity changes by at least
  1/32. The engine already tracks `changed_anim_light_bitmask`.
* **B3. Textures.** Keep PSMT8 with 32-bit CLUTs, generate mip chains offline
  (`MIPTBP1/2`; this cuts texture-cache misses on distant walls), use PSMT4 for
  the 100 world and 65 bitmap textures with 16 colours or fewer, and pad the
  36 non-power-of-two world textures.
* **B4. Mission DB stripping.** Remove editor-only tags with the existing
  `misstrip.cpp`, and keep Thief 1's mono lightmaps at 1 byte per texel in RAM
  instead of expanding them to RGBA (`RGB_LIGHTING`), a 4× saving that needs
  a `DARK_PLATFORM_PS2` branch in `ReadWR`.
* **B5. Audio.** Convert IMA-ADPCM to SPU-ADPCM at 22 kHz offline. Keep
  footsteps, UI and common foley resident in SPU RAM, and stream speech and
  ambient sound.
* **B6. Movies.** Re-encode to PSS (MPEG-2 plus ADPCM) for hardware decoding
  on the IPU.

### Planned: PS2 runtime (P-items)

* **P1. GS backend: written** (`libsrc/lgd3d/ps2/gs_backend.c`, selected by
  `DARK_PLATFORM_PS2` in `libsrc/lgd3d/CMakeLists.txt`). It implements all of
  `render_backend.h` and `runtime.h` through gsKit:
  * **VRAM:** CT32 draw buffer + Z24, plus a **CT16 dithered display
    buffer** that receives one blit per frame during vertical blank. This
    replaces a second CT32 buffer and frees about 0.57 MB, leaving a
    texture cache of about 1.3 MB at 448 lines (162 pages) or about 1.08 MB at
    480 lines.
  * **Textures:** RGBA input with 256 colours or fewer is stored as PSMT8 +
    CLUT (4× smaller). Grey lightmaps map index = level with no colour search.
    The EE copy is the master, and VRAM is an LRU cache uploaded in order
    through the GIF queue. Nothing still referenced by a queued draw is
    evicted.
  * **Gamma** is baked into CLUTs and vertex colours, so it costs nothing per
    pixel. This is exact for modulate chains.
  * **Lightmaps:** pass A writes the lightmap level into **destination alpha
    only** (`FBMSK=0x00FFFFFF`); pass B draws the base texture with
    `(Cs-0)*Ad>>7`. This is exact for Thief Gold's grey lightmaps, with 2×
    overbright headroom. Disable it with `ps2_lightmap_alpha 0`; the
    fallback is a luminance-multiply pass.
  * The 2D canvas (menus, HUD, books, automap) and movie frames stream
    through one VRAM slot in 32-line strips. Empty overlay strips are skipped.
  * Known difference: GS fog is applied before the lightmap blend, so fogged
    surfaces in dark areas get slightly darker fog than on PC.
  * Lines marked `VERIFY` in the source need checking on hardware: the
    blit fitting inside vblank, DISPFB after `gsKit_init_screen`, and the T8
    page-size calculation.
* **P2. VU1 transform.** Not needed at first. Visible sets are a few thousand
  triangles, so CPU transform plus GIF packets is enough for a first light.
* **P3. Platform services: written.** Every SDL, OpenAL, Vulkan and FFmpeg
  dependency has a PS2 replacement, selected in CMake by `DARK_PLATFORM_PS2`:

  | Layer | PS2 file | Notes |
  |---|---|---|
  | Entry, IOP | `src/entry/ps2_main.cpp` | Resets the IOP and loads 10 embedded IRX modules (`cmake/ps2_irx.cmake`, via `bin2c`). Searches for game data in `game_path=`, then `mass0:`�`mass3:/THIEF`, then `host:`, then `cdrom0:`, retrying for 3 s while the SSD enumerates. Drops the game thread to priority 64. |
  | Platform services, file I/O | `libsrc/platform/platform_ps2.cpp` | All of `platform_services.h` and `platform_io_posix.h`. Paths normalise `\` to `/` and resolve relative to the data root. The clock is the EE bus timer. Mutexes are recursive kernel semaphores. Atomics use DI/EI (the R5900 has no LL/SC). User settings go to `<root>/<store>.usr`. `LoadLibrary` returns NULL (see P4). |
  | Pads | `libsrc/input/ps2_gamepad.cpp` | A libpad DualShock 2 backend for the existing gamepad layer, so dead zones and bindings are unchanged. Analog mode is locked. Mapping: Cross=A, Circle=B, Square=X, Triangle=Y, Select=View, Start=Menu, with both rumble motors. |
  | Audio | `libsrc/sound/ps2_audsrv.cpp`, `platform_ps2.cpp` | An EE software mixer behind the engine's `cSndMixer`/`cSndSample` (details below). |
  | Window, events | `libsrc/dispdev/ps2_window.cpp`, `libsrc/gameshel/ps2_events.cpp` | Window calls are no-ops at 640�448. Movies are skipped with Cross, Circle or Start. |
  | Movies | `libsrc/actmovie/ps2_movie.cpp` | Placeholder: `Open()` fails, so cutscenes are skipped as if the file were missing. Planned: transcode to MPEG-2 `.pss` offline and decode on the IPU. |

  **Audio mixer design.**
  * Voices are mixed into stereo s16 at 22050 Hz. That is Thief's highest
    asset rate, so there is no quality loss, and it is half the cost of
    44.1 kHz. audsrv upsamples to 48 kHz on the IOP.
  * Sample handling copies the OpenAL backend: static and stream buffers,
    millibel volume, DirectSound pan law and pitch. Resampling is linear
    interpolation in 32.32 fixed point.
  * 3D sound uses OpenAL's inverse-distance-clamped model and pans from the
    listener's right vector. Occlusion is a one-pole low-pass, the
    equivalent of EFX `GAINHF`.
  * Reverb is reported as unavailable. The game then uses its dry mix, as
    on DirectSound without EAX.
  * The inner loop has no divides or modulo, because the R5900 divide costs
    about 37 cycles.
  * Silent one-shots only advance their position.
  * The mixer thread (priority 32) is woken by `audsrv_on_fillbuf` every
    512 frames (23 ms). It never spins on the mixer lock: when the lock is
    busy it sleeps 1 ms, so the lower-priority game thread can finish.
  * Stream refills and fades run in `cSndMixer::Update()` on the game
    thread, which is the engine's existing non-threaded path.
    `SndStartPeriodicTimer` returns 0 on purpose so fades advance once per
    frame.
  * Estimated cost: about 30 cycles per voice-frame, so 24 voices take about
    16 M cycles/s, roughly 5% of the EE.

  **Requires from the toolchain.** `std::recursive_mutex` (gcc with
  ps2sdk's pthread glue), plus `libpad`, `audsrv`, `patches`, `gskit` and
  `dmakit`.

  **Later, measured first:**
  * Keep frequently used one-shots resident in SPU2 RAM as hardware ADPCM
    voices. This frees EE time and avoids duplicating samples in EE RAM.
  * Save to the memory card. Saves currently go to the data root on the
    SSD.
* **P4. Scripts.** Statically recompile the `.osm` modules to C. The input is
  the PE32 x86 code, already parsed by `tools/osm32_*`; the output links in
  through the same script-manager bridge the x64 build uses.
* **P5. Remove doubles from per-frame paths.** Use the build warnings from O3
  to find them.

## 5. Your setup: internal SSD and Retro GEM

**Storage.** An internal SATA SSD read through ps2sdk's BDM stack
(`ps2dev9` + `ata_bd` + `bdm` + `bdmfs_fatfs`, mounted as `mass0:`) has
practically no seek time. The DVD drive pays roughly 100 ms or more per seek
and manages about 2–4 MB/s on scattered reads. The IOP and DEV9 bus cap the
SSD well below its PC speed, so measure it with
`tools/ps2/io_bench` (`io_bench.elf mass0:/THIEF/RES/snd.crf`) rather than
assuming a figure. The port's plan changes as follows:

* **Stream by cell instead of preloading.** Keep only the visible set's
  lightmap pages and textures plus one ring of neighbouring portal cells in
  EE RAM, and fetch the rest on demand. With seek-free storage this cuts
  resident mission data from about 10 MB toward 4–5 MB. That frees RAM for
  AI, physics and the larger motion set without lowering any quality setting.
* **Sound:** stream all speech and ambient sound from the SSD, and keep only
  footsteps, UI and common foley resident in the 2 MB of SPU RAM. Random small
  reads (`rand8k` in io_bench) are what decide the sound bank sizes.
* **Movies:** PSS streams need about 0.5–1 MB/s, which is trivial from the
  SSD.
* **Level loads:** sequential reads (`seq64k`) set the load time.
  Stripped missions (B4) are about 6–10 MB each.
* Data layout: copy the install to `mass0:/THIEF/` on an exFAT or FAT32
  partition. Stage loose, pre-baked files there rather than the zipped CRFs,
  so one asset is one contiguous read.

**Video (Retro GEM).** The backend defaults to **480p progressive**
(`ps2_video_mode 480p`, `GS_MODE_DTV_480P`), so the HDMI mod receives
a clean progressive frame with no deinterlacing and full vertical resolution
every frame. Other settings:

* `ps2_video_mode ntsc|pal` gives interlaced output.
* `ps2_video_height 480` renders 640×480 instead of 640×448, at the cost of
  about 0.25 MB of texture cache.

## 5a. End goal: a "bring your own Thief" ISO builder for PSBBN

The deliverable is a tool that takes **your own** Thief install and produces
a PS2 `.iso`. That ISO is copied to the internal SSD with the PSBBN
Definitive Project scripts and launched from the PSBBN menu. Game data is
never shipped; the tool converts whatever the user points it at.

When PSBBN launches an ISO, its loader (Neutrino/OPL-style) presents the
image as the DVD and takes over the drive. That shapes the runtime:

* **Data comes from `cdrom0:`.** The engine must not open `mass0:` itself
  while the loader owns the SSD. The disc is already the last fallback in
  `ps2_main.cpp`. The ISO build will make it the only data source and skip
  loading the BDM/ATA modules. The SSD and host paths stay for development
  builds.
* **Saves and settings go to the memory card (`mc0:`).** The ISO is
  read-only. `PlatformWriteUserUInt` and the save-game path need an
  `mc0:/BxSLUS-THIEF/` (or similar) backend with an icon.
* **ISO9660-safe names.** Use upper-case 8.3 or Joliet-free long names and
  shallow directories. The tool keeps a name map and the engine opens files
  through it, so `.mis`, `.gam` and the CRF archives resolve.
* **Asset baking happens in the tool, not at runtime.** That covers
  textures to PSMT8+CLUT, flat-lightmap tables, sounds pre-decoded or
  re-encoded to SPU ADPCM, and cutscenes to MPEG-2 `.pss`. The runtime
  loads the baked forms when present and falls back to the originals.
* **Boot files.** `SYSTEM.CNF` (`BOOT2 = cdrom0:\SLUS_XXX.XX;1`, `VMODE`),
  the ELF named to match, and any PSBBN/OPL metadata (title, art) the
  installer script expects.
* **Size.** Thief Gold's data plus baked assets fits comfortably on a
  single-layer DVD image. Movies are the largest item (about 409 MB as
  AVI).

Status: not started. First a working `thief.elf` is needed (section 6).

## 6. Verification method

### Today, on PC (validates O1 for correctness and performance)

1. Build normally, using the Windows preset in `README.md`.
2. Add `render_bench bench_off.csv` and `flat_lightmaps 0` to `user.cfg`.
   Play a fixed route, ideally a recorded demo through the same mission.
   Then run with `render_bench bench_on.csv` and `flat_lightmaps 1`.
3. Run `python tools/ps2/bench_compare.py bench_off.csv bench_on.csv`.
   `lightmap_draws/frame` should fall by roughly the mission's "engine skip%"
   column, and `flat_draws/frame` should rise by the same amount.
4. Visual check: take screenshots at the same spots with the flag on and off.
   Any difference beyond ±1 level means a misclassified polygon. Also test a
   flare or fire arrow next to a flat wall to confirm that the dynamic light
   still appears.

### On real PS2 hardware (once the EE build links)

0. Build. On Windows, run `tools/ps2/build_ps2.ps1 -Toolchain <dir>`. The
   toolchain folder holds:
   * `ps2dev\` from the ps2dev v2.0.0 `windows-latest` release;
   * `msys2rt\` with the 32-bit MSYS2 DLLs that release needs but does not
     ship: gmp, mpfr, mpc, isl, libiconv, libwinpthread, zstd, libgcc
     (`libgcc_s_dw2-1.dll`) and libstdc++ (`libstdc++-6.dll`), from
     `repo.msys2.org/mingw/mingw32`;
   * a `cmake-*` folder, `ninja.exe`, and `winflexbison\win_bison.exe`.

   **Keep the toolchain at a short path without spaces, for example
   `C:\ps2dev`.** The 32-bit GCC resolves its own location, junctions
   included, and fails with `cannot execute 'cc1'` once its internal paths
   pass 260 characters. On Linux or macOS use the matching ps2dev release
   and plain `cmake -B build-ps2 -G Ninja
   -DCMAKE_TOOLCHAIN_FILE=cmake/ps2.toolchain.cmake`.

   The first build produced:
   * `thief.elf`: 13.8 MB, or 8.8 MB stripped;
   * static footprint 15.6 MB: text 7.8 MB, data 0.4 MB, bss 7.3 MB.

   That leaves roughly 15 MB of the 32 MB for the heap, stacks and mission
   data. **The 7.3 MB of bss is the first memory target:** fixed-size
   object, light and cache arrays sized for PC. Soft-float double helpers
   are linked in, and the build logs about 1,500 `-Wdouble-promotion` sites
   for P5.

   For a first run before the ISO tool exists, copy your Thief install to
   `mass0:/THIEF` (an exFAT or FAT32 partition that BDM can see) and launch
   the ELF from wLaunchELF or ps2link.

1. Boot the ELF over Ethernet with **ps2link** on the console and `ps2client`
   on the PC (fat PS2 with network adapter, or a slim). Running over the
   network keeps the DVD free.
2. Use `render_bench host:bench_on.csv` to stream the log to the PC, or
   `mc0:THIEF/bench.csv`, or `mass:` for USB.
3. Run the same route with `flat_lightmaps 0` and then `1`, and compare with
   `bench_compare.py`. Targets: p95 at or under 33.3 ms (stable 30 Hz) in
   every mission, and no frame over 50 ms during normal play.
4. On PS2 the bench log also records `gs_upload_bytes`, `gs_draws` and
   `gs_flushes` per frame (`RenderBackendPs2FrameStats`). Keep uploads at
   2.5 MB per frame or less at 60 Hz. `gs_flushes` above 2 means the texture
   cache is thrashing mid-frame.
5. Run `tools/ps2/io_bench` once on your SSD (and on a disc, if you burn
   one) and keep the CSV. It sets the streaming budgets above.
6. PCSX2 is fine for functional tests but **not** for timing; accept
   performance numbers only from hardware.
