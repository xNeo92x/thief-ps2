# Thief Gold for PlayStation 2: handoff for Claude

This repository is a PS2 (EE, R5900) source port of the Dark Engine, based on
dima424658/darkengine (commit 2d6c131, branch ai-rework). The design,
measurements and optimization plan are in `docs/ps2-port.md`; read it first.

## Goal

1. Now: a `thief.elf` that runs on the owner's real PS2. That PS2 has an
   internal SSD and a Retro GEM. Test it there, not in an emulator.
2. End: a tool that takes the user's own Thief copy and produces an `.iso`.
   That ISO is installed to the SSD with the PSBBN Definitive Project
   script and started from there. Data comes from `cdrom0:`, saves go to
   `mc0:`, file names are ISO9660-safe, and assets are baked by the tool.
   See section 5a of `docs/ps2-port.md`.

## Rules

- Never commit, copy or distribute game assets. The user supplies their own
  copy, and the ISO builder runs locally on it.
- Ask before downloads, and name the file, source and size.
- Don't commit or push unless the user asks.

## Building (Linux / CachyOS)

```sh
sudo pacman -S --needed base-devel cmake ninja bison git
# ps2dev toolchain at /usr/local/ps2dev (release tarball or build-all.sh),
# or point PS2DEV at it
git submodule update --init --recursive
tools/ps2/build_ps2.sh            # -> build-ps2/thief.elf
```

`cmake/ps2.toolchain.cmake` adds `.exe` only on Windows hosts, so Linux
needs no change. The Windows recipe (`tools/ps2/build_ps2.ps1`) needs a
short toolchain path and 32-bit MSYS2 DLLs. It is documented in
`docs/ps2-port.md` (hardware step 0) and no longer needed on Linux.

Linux build verified on 2026-12-15 (CachyOS, ps2dev v2.0.0 release
tarball, GCC 15.2.0, extracted to `~/ps2dev`):
`PS2DEV=~/ps2dev tools/ps2/build_ps2.sh` links with 0 errors.

Last Windows build: it links with 0 errors.
- text 7.8 MB, data 0.4 MB, bss 7.3 MB.
- About 1,500 `-Wdouble-promotion` warnings. Doubles are soft-float on
  the EE, so they are worth cleaning up in hot paths later.

## 2026-12-23, evening (the console died; build 376 untested)

**The owner's PS2 failed at 15:56:15 in run 334 (build 376)**, in the main
menu, 1:43 min after the start. The output stops in normal work (56 fps, 11 ms
per frame, no error line). Most likely the power supply: a click, a short
spark, a faint burnt smell. Nothing in the port controls power, clocks or the
disc drive. Until a working console is there nothing can be tested on hardware:
ask the user before preparing a run or starting `run_ps2link.sh`.

Build 376 links without errors (text 5.4 MB, data 0.5 MB, bss 5.5 MB) and
reached only the main menu. Its fixes are **checked on the PC only**.

- **Run 333 (build 375):** 54-60 fps in most rooms, 42 at the archery range
  (24 ms of work), 49 in the sword fight (7 frames over 50 ms, longest 78 ms;
  run 332: 128 in 3 minutes, longest 265 ms). Bow and aim assist confirmed by
  the user; the arrow hit the small target 0.0 ft off.
- **Crash when the mission was restarted from the in-game menu (run 333):**
  - `wrloop.cpp` wanted the level's 1.5 MB in one piece; ~9 MB were free, but
    in pieces. The level now lives in 64 KB chunks (`[wr]` line per load).
  - `abort` -> `_exit` called the engine's `Exit()` instead of the SDK's and
    recursed until the stack ran through the heap. The engine's function has
    the symbol `lg_Exit` on the PS2 (`dbg.h`). Before, quitting never worked.
  - Out of memory in `operator new` shows a text for 30 s (`Ps2FatalScreen`).
- **Bright edges while moving, mostly in dark rooms:** two causes found.
  - 60-88 % of the lit polygons end exactly on the border of their lightmap,
    where the GS filter mixes in 1/16 of the neighbour on the page. Lightmaps
    are now read from 1/16 texel inside (`lm_inset`, `!lminset`).
  - Single-pixel gaps between a polygon clipped by the CPU and its unclipped
    neighbour: polygons drawn by the CPU are widened by 2/16 pixel
    (`ps2_widen`, `!widen`).
- **Water lightmaps over 64 texels** (miss4, 6, 14, 16, 17) were written
  through an unset index in `porthw_preload_lightmap`; fixed.
- **Speed:** single-precision ray and collision tests (`wrcast.c`,
  `wrfunc.c`, `sphrcst.cpp`, `!sphfar`), the second light ray only if an object
  shadow property exists (`objlight.c`). `[dbl]` counts the software doubles
  left (TEMP, `ps2_dblcount.c`).
- **PC tests and analysis tools** are in the repository since 2026-12-23, see
  `tools/ps2/README.md`. `tools/ps2/pctests/run.sh` runs all 17 tests in ~40 s
  (game data from `~/thief_gold`). Run it after every change to the files it
  covers, and extend it. `analysis/runlog.py` evaluates the output of a run.
- **New build folders** got CMake's `-O3` on top of `-Os` (text 8.1 MB, too much
  for the PS2's memory; older folders kept the right flags in their cache). Fixed
  in `cmake/ps2.toolchain.cmake`: a fresh clone builds build 376 again (text
  5.4 MB, every symbol of the same size) and passes all PC tests.
- **Next on hardware:** restart from the in-game menu, quitting, the edges with
  `!lminset`/`!widen` 0 and 1, `[wr]`, `[dbl]`, `o:shadowrays`, `sph:exact`.
- **Next on the PC:**
  - 8-bit lightmaps, ~1.4 MB more heap. The files hold 8 bits, the engine keeps
    32 because of `RGB_LIGHTING`, and the GS uses the brightness only. An own
    macro for the lightmap code (`LightmapEntry` = `uchar`); object lighting
    stays RGB. Places: `wrdbrend.h`, `porthw.c` (`BMT_FLAT8` pages),
    `portsurf.c`, `portlit.c`, `ptflatlm.c`, `csgemit.c`, `wrloop.cpp`,
    `drkgame.cpp` and every `hw.lm->wlog - 2` in `ptdrawhw.c`.
  - Deleting an object costs ~7 ms and creating one ~8 ms (every relation and
    ~250 properties are searched): a quick "has any" test first.

## 2026-12-23 (build 375: aim fix, fast interpreter, object creation)

Build 375 ran as run 333 (see above). Run 332
(build 374) ran for over an hour without a crash. The user stood at the
archery range most of the time (36-41 fps there), then played the sword
training: 128 frames over 50 ms in ~3 minutes, the longest 265 ms, nearly
all of it scripts and donor searches. Free heap steady at ~400 KB (range)
and ~1.1 MB (afterwards), in ~560-630 pieces.

- **Confirmed by the user:** L2 raises the bow, R2 draws and shoots.
  `fastfile` works (`snd.crf` and `intrface.crf` are read `fast`).
- **Arrows stuck ~2.3 ft right of and ~2.9 ft above the target.** Two errors
  in the aim assist (`ps2aim.cpp`), fixed and confirmed in run 333:
  - A box (`kPMT_OBB`) keeps the middles of its six faces as sub-models, so
    `GetLocationVec(0)` is the middle of its +x face. The model's own place
    is `GetLocationVec()` plus the rotated `GetOffset()`.
  - `PhysAttr` is not inherited: the arrow's gravity (66 %) has to be read
    from its archetypes. The assist reckoned with 100 %.
  - TEMP `[aim] flight` lines say how far each arrow passed from the point
    aimed at. `!aim 0 1` switches the assist off.
- **Black border around the small middle target: original data.** The wall's
  lightmap (cell 430) has the shadow of each board baked in, and only the
  small board does not cover it.
- **Script interpreter** (`osm_emu/osm32fast.cpp`, `!osmfast`, default 1):
  - It decodes guest code once into blocks of 8-byte operations and runs
    them with computed goto. Rare instructions and failing accesses go
    through the old `cCpu::Step`.
  - On the PC: ~8x fewer host instructions than the old loop. All 16 OSM
    modules (~620,000 messages) and 1.5 million random programs give the
    same results. Not measured on the PS2.
  - ~68 KB of bss. `osm:decode` is the time spent decoding, `!osm` prints
    the counters.
- **Donor cache** (`src/object/trcache.cpp`, `trait.cpp`):
  - 8192 entries of 8 bytes in sets of 8 (64 KB; before 2048 entries in
    ~130 KB). `GetDonor` is a direct recursion that caches every level.
  - A property change queries the heirs only if the object can have any
    (`ObjMayHaveHeirs`).
  - Reason: creating an object of another type needed ~100 full searches
    (16-29 ms), because every new object pushed the archetypes' entries out.
  - On the PC against a plain search: 57 million donors, 0 wrong.
- **Sound start** (`ps2_audsrv.cpp`, `FillNow`): a stream first gets a
  quarter second, not its whole ring (~6 ms); the next frames do the rest.
- **Measuring:**
  - `[hitch]` also names the parts of creating and deleting an object
    (`oc:*`, `on:*`, `od:*`), property and listener calls over 0.25 ms (the
    property's name, or `cb:<address>` for addr2line) and of starting a
    sound (`sch:*`, `sfx:*`).
  - The report made hitches of its own: each write to stdout is an IOP call
    of ~0.76 ms, 25-38 ms in one frame every 5 s. It now leaves in packets
    of 1400 bytes.
  - `host:ps2cmd.txt` is read every 2 s only in the 30 s after a batch, else
    every 10 s. `[pc]`/`[pcz]`/`[zdm]` need `!pc 1`.
- **A bow shot in run 332 took three long frames:** drawing 33 ms (scripts
  22, donors 3, the rest of creating the arrow ~8), release 24-34 ms
  (`FinishBowAttack`), impact 16-55 ms (donor searches up to 29, scripts 13).
- **Next:**
  1. Still to measure: `osm:run`/`osm:insn` with `!osmfast 1` and `0`,
     `tc:miss`.
  2. SPU2: an own IOP module that reads and plays the ADPCM itself. It also
     removes the reads and the 6-12 ms per sound start from the game thread.
     `ata_bd` has no lock: two threads must never read at once.
  3. `o:shadowrays` (`objlight.c`): a moving object re-tests all ~20 lights
     at once, 4-6 ms, and several in one frame took 29 ms. Spread the tests
     over the frames; a new object or cell can start with the last result.
     Then `pf:unlock` (24 ms when objects are deleted after a hit) and a
     bow's first model load (20-24 ms).
  4. Water textures that vanished in rectangular blocks in the stream room
     (`!wr 0` / `!wdefer 0`); not reported again since run 326.
  5. Unaligned traps left in `UpdateMedium` and `mdb_walk`.

## 2026-12-22 (training mission completed on hardware)

Runs 329 (build 371) and 331 (build 373) played the whole training mission
from the start room to the debrief screen, without a crash and without a
failed load. Build 374 ran as run 332 (see 2026-12-23).

| whole mission | run 328 (370) | run 329 (371) | run 331 (373) |
|---|---|---|---|
| average | 34 fps | 49 fps | 51 fps |
| seconds under 30 fps | 108 of 266 | 5 of 341 | 1 |
| frames over 50 ms | 254 per minute | 50 per minute | 26 per minute |
| longest frame | 366 ms | 255 ms | 166 ms |

- **Build 374 (run 332):**
  - Bow: the block button (L2) raises it with an arrow and holds it there
    (`BowAim`, `kPBS_Ready` in `drkwbow.cpp`/`drkwbow_.c`), the attack
    button (R2) draws, its release shoots. L2 released in a draw cancels it
    after 150 ms. R2 alone works as before.
  - Aim assist (`src/dark/ps2aim.h` arithmetic, tested on the PC with
    200,000 shots; `ps2aim.cpp` engine side, called from `headmove.c` and
    before `launchProjectile`). Config `ps2_aim_assist` (0..2) and
    `ps2_aim_speed`, `!aim strength speed`, one `[aim]` line per shot.
  - `fastfile` IOP module (`src/entry/iop/`): reads the big archives by
    their sector list, so seeks cost nothing (~21 ms each before). Look for
    `module fastfile ok` and `fast` in the `[fs]` line; on any mismatch the
    normal path is used.
  - The memory census runs once a minute, `host:ps2cmd.txt` is read every
    2 s.
- **Left of the hitches in run 331:** script interpreter (~370 cycles per
  x86 instruction, 26 messages in one frame at a room change), object
  creation (~100 donor searches, 11-30 ms per object), two script services
  (12-60 ms per call).

- **Run 328** crashed at the jump training: a streamed sound allocated a
  44 KB buffer nobody used, on a full and fragmented heap (`auxsnd.cpp`).
- **Leaks and memory (371):**
  - Main leak: `cIBVariableManager::Cmd` never freed its command string.
  - The donor cache (`trcache.cpp`) keeps at most 2048 entries (replaced in
    build 375).
  - Config values are heap strings instead of fixed 1 KB (~400 KB).
  - Archive streams delete themselves on the last `Release`; string tables
    are freed (`zipstrm.h`, `filestrm.h`, `resstr.cpp`).
  - `ps2_alloc.c`: small classes up to 1 KB, page chunks of 32/4/1.
  - A failed resource load resets its lock count and returns NULL.
- **Sound (371):**
  - 16 channels by default (`ps2_sfx_channels`); the EE still mixes, the
    SPU2 only plays the result.
  - New mixing loops (`ps2_mix.h`) and a table ADPCM decoder: ~4-9 ms/s.
  - Sounds over 24 KB stream from the archive, loops too. `snd.crf` has 10
    read cursors, so streams do not seek against each other.
  - The old ADPCM decoder read a stray address when a fetch took exactly
    one sample at a block start.
- **Causes of the remaining hitches, measured in run 329:**
  - File existence queries: 3.3 ms each through the IOP, up to 50 in one
    frame when a new sound starts.
  - The stick bindings: 74-104 ms/s while the stick moves (text variables,
    `sprintf`, one heap block per token).
  - Seeks in `snd.crf`: FatFs follows the cluster chain from the file's
    start, ~22 ms per 100 MB. Fixed by `fastfile` (build 374).
- **Build 372/373 (hitches; on hardware in run 331):**
  - `storedir.cpp` keeps each folder's file list (`[dir]` lines), so a
    missing name costs no query; `NativePath` (`filesystem.cpp`) is a pure
    text conversion.
  - Input binder: one block per token list, no `sprintf` for the axes, no
    command parser for `freelook`. Never free or replace a single token.
    Random inputs also found endless alias recursion and overruns of fixed
    fields; both fixed.
  - `[hitch]` line for every frame of 50 ms and more (`!hitch ms`): zones,
    IOP calls and file names of that frame.
- **Black sky (run 329; gone in run 331, the cause in the engine's path was
  not found).** Build 372 draws the sky
  cube itself after the cell loop (`ps2sky.h`, `ps2_sky_pass` in
  `ptdrawhw.c`, `lgd3d_ps2_sky_poly`) and sets the whole draw state, so
  nothing left over from other drawing can matter. `!skyz 1` = own cube
  (default), 2 = the engine's cube as in build 371, 0 = the engine's way.
  - `[sky]` lines: draw state before the pass, faces drawn, covered area.
  - A camera in no cell is drawn from its last cell if it is less than 8
    units away (`[view]` lines); before, the whole level was drawn without
    sky or objects.
  - `zfar` is 2048 on PS2: everything beyond it gets the sky's depth, and
    with 256 the sky would cover far buildings.
- **Debrief screen:** its colours are right. The picture in GS memory equals
  `DEBRIEF.PCX`; the pink in the user's photo is not in it (camera or TV).

## 2026-12-21 (training mission plays to its end; scripts run)

Runs 326 and 327 on hardware: the training mission (`miss1`) plays from
the start room to `FinalDoor` (obj 231). Voice-overs, doors, the sword,
bow and combat training, the items (apple, key, potion), the rope and the
jump all work. Both runs then crashed at the switch to the debrief screen.
Build 370 has the fixes below; it ran as run 328 (see 2026-12-22).

- **Original behaviour, not bugs:**
  - The sparring partner takes no health from the player. The Starting
    Point (obj 5) has the `DamageRebound` script (MISS01.OSM), which heals
    every hit right away with a RestoreStim, and `PlayerCreate` copies it
    to the player through `CloneObject` (plyrloop.cpp).
  - "The room after the climbing room" is the mission end.
- **Mission scripts** run in the x86 interpreter (`libsrc/script/osm_emu`,
  on by default; `ps2_no_osm` turns it off):
  - Guest memory is paged and backed only once written.
  - Images load without their debug data, so a module costs ~0.4 MB
    instead of 1.2-1.4 MB.
  - Service strings are copied a page at a time.
  - `getenv` for the trace is read once (`scrptman.cpp`).
  - `!osm` reports guest memory, heap blocks and host calls.
- **Memory for them:**
  - Portal limits cut to 1024 active cells, 4096 clip regions and 1280
    visible objects (`h/darklimit.h`, ~2.4 MB).
  - g2 scan buffers cut to 1024 lines (`scancvt.h`, ~1 MB).
- **Fixed in the mission (on hardware):**
  - Picked-up items stayed on the table, then floated in the air.
    `contain.cpp` also listened to Modify, so a link born with its data
    (Birth|Modify) matched no `switch` case and `kContainAdd` was never
    sent. It now switches on the masked type.
  - Unaligned traps in physics: ~17,000/s in `CheckSphereVsOBB` and
    ~9,000/s in `CheckTerrainCollision`, fixed with `PhysLoadVecU`.
    Remaining: `UpdateMedium`, `mdb_walk`.
  - Textures:
    - A failed load is not retried in the same frame.
    - A failed bitmap's pixel pointer is no longer used as a texture id;
      this froze the game at the first outdoor view.
    - 8-bit textures go to the GS as indices plus a palette, with no
      256 KB RGBA temporary.
    - EE texture memory has a budget (`!texbudget`, 2560 KB): over it,
      the manager swaps or dumps as on a full VRAM.
  - Allocations that can fail no longer crash:
    - The selection display keeps its canvas per slot (`drkinvui.cpp`).
    - A canvas without pixels is NULL (`canvas.c`); callers skip the frame
      (`statbar.cpp`, `drkldout.cpp`).
    - The debrief image is skipped when it cannot load (`panlmode.cpp`).
  - The sky cell `draw_region(MAX_REGIONS)` read past `portal_flatlm` and
    `portal_wrext_*`; both now have one more slot, and `portdraw.c`
    restores the cell's own tables afterwards.
- **Files** (`filestrm.cpp`, `storezip.cpp`, `zipstrm.cpp`):
  - Resource archives are read through a descriptor and the stream's own
    block buffers, not stdio. stdio made 1 KB IOP reads plus an `fstat`
    per seek, ~200 ms of waiting per second in the outdoor fight.
  - IOP reads start block-aligned and land in 64-byte aligned memory.
    Unaligned reads came back wrong in build 367.
  - A zip entry's local header is read only once.
  - Deflate entries unpack lazily, straight into the loader's buffer. The
    input is streamed in 16 KB pieces through static buffers, so there is
    no compressed temporary.
- **Sound:**
  - Sounds longer than 2 s play from a 1 s ring (`ps2_audsrv.cpp`).
  - A sample whose start failed is ended, so its schema finishes. The
    training's voice-over manager had waited for `SchemaDone` forever.
  - A sound whose load failed is not tried again for 2 s (`appsfx.cpp`).
- **Memory, run 327:** ~2 minutes after the load the heap is full and in
  ~1000 pieces (largest free 18-150 KB). Voice lines failed (KE1TR020,
  041, 042), and the end-of-mission screen switch crashed.
  - Small blocks grow ~110-150 KB per minute, mostly the 8-32 byte slab
    classes. Sound samples, sources and refs do not leak.
  - `[mem]` lines every 10 s (`Ps2MemCensus` in ps2_alloc.c, also
    `!census`) give the heap walk, used blocks by size, slab classes,
    resources by type and sound buffers.
- **Stutter, run 327:** the rate fell from ~55 fps in the start room to
  16-27 fps later. `[gs] frames` now also prints `max=` and `hitches=`
  (frames over 50 ms).
  - Rooms with sky: each of ~40 sky polygons per frame drew the whole
    background cube, clipped to it in soft-float doubles (portbg.c): ~15-18
    ms per frame, 16-18 fps.
  - 20 s at 19-27 fps with the Room System at 450-670 ms/s (sound
    propagation and AI hearing). The cause is not known yet.
- **Build 370 (run 328):**
  - Mission end: `init_size_table` probes texture sizes with header-only
    bitmaps. It had allocated up to 128 KB per size on every screen mode
    change, `gr_alloc_bitmap` returned NULL, and `set_flags` crashed.
  - Sky (`ptdrawhw.c`, `!skyz`, default 1): a sky polygon writes only the
    far z, as the star sky's z mode does. After the cell loop,
    `ps2_sky_pass` draws the cube once at that z with the z test, through
    the engine's own clipped path with the screen as the clip polygon.
  - One-shot sounds over 48 KB play streamed from the archive
    (`SFXFLG_STREAM`, `CreateNRezStreamedSoundSource`), not loaded whole.
  - Leak finder `!leakcls 32`: the census lists the callers holding that
    slab class. `operator new` (ps2_cmdchan.cpp) passes its caller.
  - Zones for the Room System spike: `snd:resolveP`, `snd:hearloop` and
    `snd:ainotify` (psndinst.cpp).

## 2026-12-20, evening (start room at 60 fps; measured on hardware)

- **The start room runs at 60 fps**, also while the guard is in view.
  Without the TEMP instrumentation a frame is ~14 ms of work (~16 ms with
  the guard); with it, ~17 ms (55 fps). Measure the real numbers with
  `!poll 5000` and `!diag 0`, which leaves only the `[gs] frames` line.
- **Async present in 3D scenes** (`gs_backend.c` `present_frame`,
  `!async3d`, default 1). The synchronous path waits for the GS to finish
  the frame and then for the vsync. With ~12-15 ms of CPU work plus the GS
  time that misses the vblank, so the frame takes 33 ms: 46-50 fps at
  15 ms of work, 57-60 fps with `!asyncms 12`. Frames that began a 3D
  scene (`RenderBackendBeginScene` in the same present) now always present
  asynchronously: a steady 60 fps at 13-15 ms. Menus keep the work limit
  (`!asyncms`, 15).
- **Attachment cache** (`drkrutil.cpp`, `!attcache`): Dark's object
  wrapper (`drkrend.c` `dark_render_object`) asked the contain system for
  belt and alt attachments of every rendered object, twice per frame (link
  queries and iterator allocations, ~52 us per object). The results are
  cached per object; `contain.cpp` bumps `g_ps2ContainGen` on every
  Contains link birth, death or data change and on every database message
  (reset, load).
- **Alpha cache** (`rendprop.cpp` `ObjAlphaGetCached`, `!alphacache`):
  translucency start and stop read the alpha property for every object
  (~15 us each). The cache shares the render property generation; the
  property's listeners invalidate it.
- Together the object queue went 225 -> 196 ms/s (~0.5 ms per frame).
- **What the instrumentation costs** (~2.5 ms per frame):
  - the zones (~80 cycles per call, ~140,000 calls per second);
  - the report once per second (~6 ms: `mallinfo`, the stack scan,
    printf over ps2link);
  - the command channel reading `host:ps2cmd.txt` (~8.5 ms per read,
    every 500 ms; `!poll ms`).
  - The loop clients' zones scanned the whole zone table on every call:
    each loop mode has its own copy of a client's name, and the table kept
    only the first pointer (fixed: the key follows the caller).
- New zones: `lp:*` (main loop, game shell, present, report, command
  channel), `dk:*` (Dark's object wrapper), `ro:*` (object render
  overhead).
- Left per object outside drawing: light setup ~60-80 us for MD models,
  pick ~16 us, model functions ~14 us, setup ~15 us.

## 2026-12-20, afternoon (creature meshes; measured on hardware)

- **Creature meshes on a PS2-own path** (`libsrc/mm/render.c`
  `mm_ps2_render`, `!mmfast`, default 1). Meshes have no queue path,
  and r3's parent object is the world. Per segment the path runs:
  - the joint callback;
  - the segment transform without r3's stack (`r3_ps2_object_trans`,
    object.c);
  - points on VU0 into compact buffers (`r3_ps2_xform_pts`, xfrmproj.c:
    x, y, z, w and sx, sy; bails out if a point needs clipping);
  - weighted vertices through a sink (`mm_ps2_weighted_points`,
    xformseg.c);
  - lighting with the segment's o2w (`mm_ps2_multi_light`, mlight.c).

  After the segments come the stretchy normals on the compact buffers,
  colours per vertex, and triangles into the MD VU1 batch
  (`Ps2GsMdListTris`). A model's corners, triangle offsets and uv qwords
  are baked once (`mmf_bake`). `!mmfast 2` computes both paths and counts
  the differences (`mf:bad*`).
- **Check:** with the exact parts (`!mmwfast 0`, `!r3objfast 0`) the
  results are bitwise identical. With all fast parts only rounding
  remains: points under 1e-5 relative, screen under 1/4 pixel, light
  under 1/512, same back-face decisions.
- **Result:** the guard ("A merchant": 29 segments, 332 polygons, 251
  vertices) went from ~2.2-2.4 to ~1.25 ms per frame, of which ~0.07 ms
  are the TEMP zones (~80 cycles per zone call). With the guard in view
  46-47 -> 49-50 fps; without it 54-55. Image checked with `!gsshot`.
- **The toggles** (default 1, each measured in a guard pass):
  - `!mlvu0`: the light kernel on VU0 (`ml_vu0_verts`), 4 near and 4 far
    lights per instruction. MD models use it too: `md:vlight` 21 -> 13
    ms/s. `!mlvu0 2` compares it with the C loop: no value off by more
    than 1/1024.
  - `!mlsoa`: the light constants are built once per model from the
    world-space lights, and per segment all lights are turned into
    segment space at once on VU0. Light per segment 13 -> 9 us.
  - `!mmwfast`: a polynomial sine in the slerp. Weights are nearly unique
    per vertex (merchant: 68 weighted vertices, 55 weights), so the weight
    cache rarely hits. Saves ~0.07 ms.
  - `!r3objfast`: when the parent is the identity, o2w = t, and w2c * t
    is computed inline. Saves ~0.05 ms. On the EE, `mx_mul_trans(I, t)`
    is not bitwise t (`!r3objfast 2` counts the differences), so this
    path differs in the last bits.
  - `!cretjc`: the creature and the neck override (a ghost hash search)
    are looked up once per model. The joint callback per segment went
    4.1 -> ~1.7 us.
  - `!mftri`: triangles come straight from the point, uv and colour
    arrays; the fan size is patched in with pcpyud/pextlw/pcpyld. Draw
    ~0.29 -> ~0.2 ms.
- **Left per guard:**
  - weighted points ~0.3 ms (arc ~3 us per chunk, the slerp loop, the
    VU0 sink for ~5 points per chunk);
  - light ~0.23 ms (mostly the per-vertex kernel now, with its 4 VU0
    divisions);
  - draw ~0.2 ms;
  - stretchy normals ~0.1 ms.

  Only a model-wide pass (all vertices in one VU0 or VU1 run instead of
  per chunk) would cut much more.

## 2026-12-20 (measured on hardware)

- **Particles as GS sprites** (`gs_backend.c` `Ps2GsDrawSprite`, called
  from lgd3d's `do_quad_light`, `!sprites`, default 1): each disk particle
  is one SPRITE (UV texel coordinates) instead of a quad of 4 lgd3d
  vertices drawn as two triangles through VU1. Position, z, fog and colour
  are converted as VU1 does; the state is Ps2GsDrawLgd3d's. Sprites with
  the same state share one REGLIST packet (RGBAQ, UV, XYZF2, UV, XYZF2,
  NOP: 3 qwords each), kept open while nothing else is written to the
  stream. The early return must also reset lgd3d's fill type (the end of
  `do_quad_light`), else HUD and creatures drew in blend mode. Torch
  flames/smoke `pr:draw` ~90 -> ~36 ms/s, `p:post` ~293 -> ~250 ms/s
  (~0.8 ms per frame), 50 -> 53 fps in that view.
- **Particle groups set the state once** (`pgroup.c` `RenderDiskSprites`,
  lgd3d `lgd3d_ps2_sprite*`, gs_backend `Ps2GsSpriteBegin/Fast`,
  `!pgsprites`, default 1): fill type, alpha palette, texture and the
  packet checks once per group; each particle then only computes size,
  level, colour, clip and z and appends its sprite. `pr:draw` ~35 -> ~25
  ms/s (~0.2 ms per frame, ~3.9 us per particle). Building each sprite in
  the cache and storing whole qwords into the UCAB stream saved nothing
  (tried and removed).
- **No object lighting for particle groups** (`rendobj.cpp`, `!pglight 1`
  = old): they draw in fixed colours and never read the lights; ~45 us
  per group, ~0.17 ms per frame (4 flame/smoke groups).
- Object block in the start room (`rq:*` zones in `rq_render_queue`):
  opaque ~2.8 ms per frame with the guard, ~2.1 without (door ~0.6,
  torches ~0.5 each: light ~60 us, `md:transform` ~130, `md:render` ~140,
  `rm:get/tex/props` ~50); transparent (particle groups) ~1.5 ms. Object
  bounds for the hiding test (`ph:bounds` ~0.75 ms): world bbox ~30 us per
  model (property lookups, 8 corners), screen octagon ~13-25 us; a cache
  could save at most ~0.3 ms (the octagon follows the camera), not done.
- **Clip codes inside the VU0 transform loop** (`xfrmproj.c`, `!vu0code`):
  `r3_projectspace_code_points`' tests on the point just written instead of
  a second pass. Image identical; only ~0.05 ms per frame (the second pass
  was cheap).
- Objects in the start room cost ~3 ms per frame (3 torches and a door at
  ~0.45-0.5 ms each); a visible guard ~2.8 ms.
- **Clip codes from the VU0 CLIP instruction** (`xfrmproj.c`
  `vu0_point_code`, `!vu0clip`, default 1): nearly every point has
  z < `near_limit` (128), so r3's codes took four branching float compares
  per point. CLIP judges x against |w| = z * x_clip and y against
  z * y_clip, exactly r3's strict tests while z >= 0 (points behind the
  camera and the screen test for z > 128 keep the C code). `!vu0clip 2`
  computes both: 0 mismatches in ~72,000 points per second. Image
  identical; `x:vu0` ~46 -> ~40 ms/s (~0.1 ms per frame).
- **Traversal is compute bound, not memory bound** (TEMP experiment,
  removed): each cell's transform, portal summaries and `examine` run a
  second time right after the first (warm caches): cellxform 31 -> 28,
  psum 29 -> 25, examine 15 -> 10 ms/s. A compact per-cell layout would
  therefore save little. The VU0 transform costs ~150 cycles per point
  (~73,000 points in ~3,500 calls per second, setup per call included).
  Two points per loop pass (B's transform and both CLIP judgements during
  A's division) was slower (~165 cycles): the loop is not bound by the
  division wait (tried and removed).

## 2026-12-19, late (start room 54-55 fps; measured on hardware)

- **Baked world polygons** (`ptdrawhw.c` `ps2wr_*`, `!wr`, default 1): a
  PS2-own draw for the cell polygons, called from `draw_region_lgd3d`.
  When a cell is first drawn, each polygon with a lightmap is baked into a
  64-byte record (plane, bounding sphere, mip data, lightmap base, texture
  id and size, flat level) and a block in memory the CPU then never reads
  (anchor with the corner count, mapping M0-M2, B, world corners; written
  through UCAB). Records and blocks live in two rings (3072 records, 384 KB
  of blocks); the oldest cells are dropped when a ring wraps (a cell drawn
  in this frame is never overwritten; one drawn in the last frame waits for
  the stream first). `wrloop.cpp` resets everything when the world is freed.
- Per frame a polygon costs the back-face test, a sphere test (behind,
  off one side, inside the 4x guard band, against the cell's clip
  rectangle), `compute_mip_core` (same arithmetic as `compute_mip`), the
  lightmap lookup or the flat level, and one entry in the deferred list.
  The flush sends per polygon a 3-qword UNPACK (lightmap scale and offset,
  colour) and a REF tag whose UNPACK sends the baked block
  (`Ps2GsDrawWorldStatic`/`Ps2GsDrawWorldFlat`, `vu_ws_*`). The new VU1
  entry `PS2Vu1Lgd3d_WorldS` transforms the world corners with the
  object-to-camera matrix (header) exactly as the VU0 cell transform does,
  so the image is the same; flat-lit polygons run its first pass only (LS
  1, LO 0, base texture, colour per polygon).
- Polygons whose sphere may cross the near plane or leave the guard band
  (~25 per frame in the start room), moving, sky or self-lit ones, and the
  ones with changed textures take the engine's path. The sphere test keeps
  a few polygons the octagon test would drop; they lie behind nearer,
  z-written surfaces.
- Image compared with `!gsshot` in four views (`!wr 1` vs `!wr 0`): only
  the torch flames differ. `p:draw` ~4.4 -> ~3.0 ms per frame; 49-50 ->
  54-55 fps (the per-zone miss counters cost ~1 fps).
- Left: the flush opens ~24 batches per frame at ~15 us each (texture
  change, `mt_get_passes`, header), ~2.4 us per further polygon; ~7 us per
  polygon in the cell loop.
- **Fixed bright patches** (seen on pillar bases while walking, since
  `!wdefer`): a world VU1 batch runs pass A (lightmap -> destination
  alpha) for all its fans before pass B (base * destination alpha). A
  deferred group holds polygons of many cells, so a hidden fan's pass A
  replaced the alpha of a nearer fan of the same batch, which then showed
  the hidden fan's (bright) lightmap. Pass A now writes z when the z test
  is on (`state_regs`); immediate draws are unchanged. A per-cell z bias
  was tried first and had no effect (not a z tie).

## 2026-12-19, night (start room 52-53 fps; measured on hardware)

- **Cache misses measured** (EE performance counters, TEMP `[pc]`/`[pcz]`
  in portal.c): the traversal had ~8400 D-cache misses per frame against
  ~1800 I-cache misses. Per step: vertex transform ~3.8 per vertex, portal
  extent ~11 per portal, `examine` ~24 per cell. A cell's points are
  transformed when it is reached but its portals are clipped only when it
  is explored, after other cells have evicted them. Counters must be
  stopped after use: one that reaches bit 31 raises an exception nothing
  handles (a hang in the menu), and they survive a ps2link restart, so
  `main` stops them at boot.
- **Portal summaries** (`portal.c` `make_portal_summaries`, `!psum`,
  default 2): right after a cell's transform each portal's back-face
  result and its screen octagon are stored; exploring intersects the
  octagon with the cell's region (`PortalClipFromOctagon`, portclip.c).
  Mode 1 clips with r3 first (exact), mode 2 takes the unclipped corners
  for portals in front and inside the 4x guard band (never smaller, about
  the same cells), rejects portals off one side, and clips the rest. Water
  portals keep the old path. Image identical; `p:traverse` ~2.7 -> ~2.3 ms
  per frame. Mode 1 alone saved only ~0.15 ms: r3 clipping costs ~3.5 us
  per portal even with warm data.
- VU0 cell transform prefetches source and destination
  (`xfrmproj.c`): its D-cache misses halved, ~23 -> ~20 ms/s.
- Zones count D-cache misses too (`[zdm]`, `h/ps2zone.h`; only inside
  the traversal and the world draw, where the counters run). World draw
  ~11000 misses per frame: `wd:flush` ~35 per polygon, early tests
  (`dr:uvpre`) ~13 and `dr:defer` ~12 per surface.
- **Tried and removed:** building each deferred polygon's VU1 block at
  defer time (cached buffer, flush only copies): `dr:defer` misses 12 ->
  29 per polygon (write-allocate of the buffer), `wd:flush` misses only
  35 -> 28, 52-53 -> 49-50 fps. The flush's misses may partly be the
  writes to the VIF stream, not the points. Prefetching the next surface's
  render info and points in `draw_region_lgd3d` saved nothing.

## 2026-12-19, late night (start room 51-52 fps; measured on hardware)

- **Whole MD models from baked lists** (`md/render.c` `md_ps2_list_draw`,
  `!mdlist`, default 1): each model's polygons are baked once (`mdb_*`,
  48-slot cache keyed by model pointer and offsets) into corner lists
  grouped by texture or by solid colour (point index | light index << 16,
  u, v). A frame checks every point (in front, inside the 4x guard band),
  converts the light values to GS colour quadwords once per light
  (`lgd3d_ps2_md_list_colors`/`_solid`, `Ps2GsMdColorQw`), sets the state
  once per group (`lgd3d_ps2_md_list_tex`, `Ps2GsMdListBegin`) and writes
  the visible polygons (normal dot product) into the MD VU1 batch
  (`Ps2GsMdListPoly`). No BSP walk: objects are drawn with the z test, and
  models with blended materials, vcalls, wire polygons, blending or
  alpha < 1 keep the old path. Torches have 17 untextured vcolour
  polygons (the bowl), so solid groups are needed.
- Image identical (`!gsshot`). Torch draw ~0.71 -> ~0.40 ms, `md:render`
  ~70 -> ~32 ms/s, `o:draw` ~160 -> ~126 ms/s; 50-51 -> 51-52 fps.
- Left per torch: `md:transform` ~135 us (points, lights, normals),
  `md:render` ~125 us, object setup/light ~140 us.
- Measured after it (per frame in the start room): 4 flame/smoke particle
  groups of ~30 particles ~0.7 ms (~57 us transform/animation, ~105 us
  drawing each: ~2 us building the lgd3d quad, ~2 us flushing it as two
  indexed triangles); light setup ~55-75 us per object (`ObjGetRadius`
  ~18 us, light loop ~26 us); a torch's solid colour group ~35 us (colours
  for all ~70 light values), its texture group ~7 us. Setting the particle
  texture/alpha palette once per group instead of per particle saved
  nothing (tried and removed). A GS sprite per particle would cut the
  drawing to ~0.3 us each (~0.4 ms per frame).
- Portal traversal (`p:traverse` ~2.6 ms per frame, ~45 cells, ~360
  portals, ~970 cell vertices): portal extents ~0.65 ms (`pc:r3clip`
  ~2.4 us per portal, octagon ~1.4 us), cell vertex transform ~0.65 ms
  (VU0 ~0.45 us + clip codes ~0.35 us per vertex), `examine` ~0.3 ms.
  Skipping r3's frustum clipping for portals in front and inside the
  guard band (octagon from the unclipped corners) saved only ~0.08 ms:
  the fast path still cost ~3.3 us per portal, so the time is the loads
  of scattered cell data (points, planes, portal records), not the
  clipping (tried and removed). ~60 us per cell for ~22 vertices and ~8
  portals means memory and I-cache misses dominate; only a compact,
  contiguous per-cell record and one tight traversal loop would cut it.


A PS2-own world draw instead of the engine's per-polygon one. Each part has
a `!` toggle; images compared with `!gsshot` (1-2 edge pixels differ).
- **Facts it rests on:** in hardware mode the engine never clips world
  polygons to portals (`portclip_clip_polygon(..., NULL, ...)` is only a
  trivial reject); the image comes from drawing cells back to front, every
  world polygon writing z without testing it. `RenderBackendBeginScene`
  clears colour and z. Lightmaps are preloaded (`portal_preload_lightmaps`,
  `porthw_end_frame`) before the cell loop and do not change during it.
  Objects are queued and drawn in `p:post` with the z test.
- **Deferred world polygons** (`ptdrawhw.c`, `!wdefer`): lightmapped
  polygons on the VU path are collected in groups of the same fog,
  lightmap page and texture (`ps2_world_defer`) and drawn after the cell
  loop with the z test (`ps2_world_flush`, `lgd3d_ps2_world_list_*`:
  projection once per list, texture state once per group). Immediately
  drawn polygons still write their true z, so the nearer surface wins
  either way. The z-buffered star sky (fake far z), sky spans and the
  background hack flush the list first. VU1 batches 2130 -> ~1000/s.
- **Guard band** (`!guard`): lightmapped polygons that cross the screen
  edge but lie in front of the camera and within 4 half-widths/heights of
  the centre are deferred unclipped; the GS scissor clips them (12.4 GS
  coordinates cannot overflow there). If such a polygon is not deferred
  after all, r3 clips it as before. r3 clipping: ~1500 -> ~0 polygons/s.
- `p:draw` ~289 -> ~150-200 ms/s (~7.2 -> ~4 ms per frame).
- **Async present limit** (`gs_backend.c` `present_frame`, `!asyncms`,
  default 15): frames under 22 ms waited for a vsync and ran at 30 fps
  once the work fell to ~21 ms. Now frames over 15 ms present async;
  menus (~11 ms) keep the vsync wait. 40 -> 51 fps together with the above.
- Next: cache each polygon's static texture mapping (`dr:uv`), cheaper
  per-polygon visibility/mip/lightmap lookups; guard on lightmapless
  polygons.


- **`!modelkeep` fixed and on:** torch tweqs switch models ~24 times a
  second. `ObjLoadModel` looks up the new model, then drops the old one's
  ref, then adds the new ref; the keep ring freed its oldest entry inside
  that drop, which could be the new model (still at 0 refs), so the object
  pointed at a free slot that the next load filled with another model.
  Ring entries are now freed only at the start of `objmodelLoadModel`
  (`ModelKeepTrim`), and an older entry of the same model is cleared on
  insert. Model loads gone; Engine Features 33 -> 25 ms/s.
- **World polygon u/v on VU1** (`!worldvu`): new VU1 entry
  `PS2Vu1Lgd3d_World`; for lightmapped polygons that need no clipping,
  `ptdrawhw.c` sends the texture mapping per polygon (7 qw) and per corner
  the world and projection-space point; VU1 computes both passes' u/v and
  the screen position (`vu_w_*`, `Ps2GsDrawWorldFan`, pass selection shared
  with the MT path in `mt_get_passes`). Image identical; ~8-10 ms/s
  (`pd:surf` 32.6 -> 31.7 us). Clipped polygons (~32%) keep the CPU path,
  and ~70% of the VU polygons open a new batch (texture change or a CPU
  polygon in between).
- **A visible guard costs ~3.2 ms per frame** (start room, it walks past
  every ~33 s): per-vertex lighting ~0.8 ms (~250 vertices, ~3.3 us each),
  per-segment overhead ~0.5 ms (~26 segments), weighted vertices ~0.3 ms,
  drawing ~0.7 ms, object light setup ~0.4 ms.
- **Guard segments** (`xformseg.c`, `!mlbuf`): a segment chunk has only
  ~10 vertices, so fixed costs dominate (~78 us per segment, ~25
  segments). The lighting output came from a Malloc/Free pair per chunk;
  a fixed buffer cut a segment to ~55 us (~0.6 ms per frame with the guard
  in view). The lighting per vertex is only ~250 cycles (`ml:vmajor`), so
  VU0 would not pay; the rest per segment: lighting call ~16 us (object
  space lights ~5, clamp ~5), weighted vertices ~20 us per weighted chunk,
  joint ~6 us, object push ~6 us. Mesh drawing (`mm:render`) is ~4 us per
  triangle through r3d, about what the MD VU1 path costs, so not moved.
- **Tried and removed:** a bigger lightmap pass cache (8 -> 32 entries:
  entries then go stale with the queue batch, no gain) and switching the
  base texture inside an open world VU1 batch (worked, image identical,
  ~2100 -> ~1400 batches/s, but no time saved). The world path costs
  ~24 us per VU polygon in many small steps of ~1-3 us each, nearly all
  data cache misses on scattered structures (W, G, textures, cache
  entries, lgd3d/tmgr state). Patching this path further gives ~1% per
  step; a world renderer built for the PS2 (baked per-polygon records,
  REF tags, transform on VU1) is the lever.
- `st_same`/`*_proj_same` read structs and float arrays through
  `uint32_t *`; with strict aliasing GCC may drop a preceding store (a
  modified copy compared as unchanged). They now use a `may_alias` type.


- **MD model polygons projected on VU1** (`!mdvu`, default 1): new VU1
  entry `PS2Vu1Lgd3d_Model` (`vu1_lgd3d.vsm`) gets per corner the r3
  projection-space point, u/v and colour (3 qw) and does lgd3d's `setxyz`
  (x/y offset, z normal or z1/z2) itself; polygons with the same texture and
  state share one fan batch (`vu_md_*` in `gs_backend.c`, called from
  `lgd3d_ps2_md_poly`). Clipped polygons and blended materials keep the old
  path; subobjects (doors) are unchanged because r3 still transforms the
  points. Image identical (`!gsshot`), but only ~5-10 ms/s gained:
  ~1800 cycles per polygon remain, mostly memory stalls (colours ~380,
  batch check ~320, a new batch ~2000 every ~7 polygons).
- newlib's `memcmp` compares byte by byte (~400 cycles for an `sState`);
  the batch checks now use `st_same` (word compare), also for world fans.
- Model GS passes are cached for 4 textures (`md_pass`).
- A bigger gain would need whole models on VU1 (points once, index lists,
  backface on VU1), at most ~0.5 ms per frame; not planned for now.


All on hardware, each with a `!` toggle (default on unless noted), images
compared with `!gsshot` (only the torch flames differ).
- **World polygons batched on VU1** (`!mtbatch`): consecutive lightmapped
  fans with the same passes go to VU1 as one batch. New VU1 entry
  `PS2Vu1Lgd3d_Fans` (`vu1_lgd3d.vsm`) writes a GIF tag per fan (NLOOP from
  the fan's first vertex, qw 3 y) and an end tag. The batch stays open in
  the VIF chain; `vs_ensure`/`vs_kick` close it before anything else is
  written. ~25 ms/s. Only ~1.7 fans per batch: consecutive polygons nearly
  always differ in base texture (mip levels count) and a cell has ~2-3
  visible polygons, so sorting a cell's polygons by texture gained nothing
  (tried and removed).
- **Render property cache kept across frames** (`rendprop.cpp`,
  `!propframe 1` = old per-frame flush): ~1500 lookups/s at ~10 us each
  came from the flush alone; changes reach it through the listeners.
  ~40 ms/s (particle groups, sort step, physics).
- **Object bounds pool** (`rendobj.cpp`): the per-frame screen-bounds
  cache comes from a fixed pool instead of new/delete, and the frame end
  clears only the used entries instead of the whole object array.
  ~20 ms/s.
- **Clip tests before the UVs** (`ptdrawhw.c`, `!earlyrej`): view-cone
  codes and the portal test run before the texture coordinates; ~5 ms/s.
- **Measured and kept as they were:** `!objhide 0` (the hiding test costs
  what it saves); `!modelkeep 1` still draws torches wrong (the freed slot
  is reused by another model while an object still points at it).
- World drawing per drawn polygon is now ~60 us: ~22 us handing it to the
  GS, the rest UVs, clipping, mip choice and state. Models (torches, door)
  ~0.4 ms each; only a separate MD -> VU1 path would cut that much.

## Night of 2026-12-18 (start room 38-40 fps in the same view, measured on hardware)

All measured in the start room; each change has a `!` toggle in
`ps2_cmdchan.cpp` (default on) and the image was compared with `!gsshot`.
- **Hardware square root:** `sqrtf` was newlib's bit-by-bit software loop.
  `-fno-math-errno` (toolchain flags, also in the CMake cache) makes it the
  FPU's `sqrt.s`. `-fsingle-precision-constant` was already global.
- **World polygons** (`ptdrawhw.c`, ~13 us less each):
  - UV loop inline with prefetch (`!uvinline`); the matrix library loads
    every float unaligned-safe (`MX_PS2_UNALIGNED`).
  - Lightmap UVs on the stack instead of two `temp_malloc`s.
  - `lgd3d_set_texture_wrapping` skips an unchanged sampler (`!wrapskip`):
    it flushed lgd3d twice per polygon.
  - Pass cache with 8 entries (`gs_backend.c`, `!mtreuse`): misses came
    from base texture changes.
- **Creatures** (50-100 -> ~30 ms/s):
  - Motion data pointer cached while the motion is locked
    (`MotDmngeData`, `!motcache`); `DataPeek` took the resource lock per
    joint.
  - `quat_slerp` copies at t=0 (frames are whole).
  - The PLAYTEST `ValidateCreaturePosition` is off (`!cretvalid`).
- **Config lookups:** cached by name pointer (`config.c`, `!cfgcache`):
  ~1300 `config_is_defined` per second in game code, ~6 ms/s.
- **Models:**
  - MD polygons straight into lgd3d (`md/render.c`, `!mddirect`).
  - The lgd3d polygon buffer sits in the scratchpad (`!lgdspr`).
  - Lighting loops vertex-major (`mlight.c`, `!mlvert`): normal and point
    are read once.
- **Unaligned traps fixed:**
  - Mesh vertex weights (`xformseg.c`, ~3300/s with the guard in view;
    guard 4.5 -> 2.8 ms per frame).
  - Physics positions (`PhysLoadVecU` in `phutils.h`: `EqualVectors`,
    `SetLocationVec`, `UpdateMedium`).
  - No new traps in the start room now.
- **HUD canvas:** empty in the mission, but scanned every frame. It is now
  scanned every 4th frame after 8 empty ones (`!ovskip`); Screen Manager
  30 -> 7 ms/s. Not verified yet: HUD texts (item names, messages) still
  appear.
- **Particles and render properties:**
  - Cached particle group list; idle groups are visited every 4th frame
    (`!pgcache`).
  - Per-frame cache for `ObjHasRefs`/`ObjRenderType` (`!propcache`).
- **Measured and kept as they were:**
  - The object hiding test costs as much as it saves (`!objhide 0`: same
    total).
  - Physics with only the player moving is spread thin (~0.4 ms per frame).
  - `-O2` for portal/r3d/mm had no effect.
- The zone table was full again (new zones were dropped silently); it now
  holds 512.
- The watchdog prints only after 10 s without frames: a print during the
  load once coincided with a crash in `_fxio_intr` (`rpc_packet_free`).

## Late on 2026-12-18 (start room 32-36 fps in this view, measured on hardware)

- MD models (torches, door): only ~1.6 texture switches and ~2 lgd3d
  flushes per model, so grouping by texture would save little. The cost is
  spread over r3d clipping, vertex conversion and the VU1 share per
  polygon; only a direct MD -> VU1 path would help.
- Property lookups cost ~15 us cold, ~2.7 us when repeated (EE 16 KB
  I-cache / 8 KB D-cache misses), and the donor cache hits almost always
  (~4950 hits, 27 misses/s). Fewer lookups per object is the lever.
- Object visibility test (`check_for_object_hiding`, portal.c): ~16
  objects per frame tested, ~2 hidden. Screen bounds now come from the
  world bbox that `portal_obj_bounds` already fetched
  (`WorldBoxScreenBounds`, rendobj.cpp; `!wbounds 0` = old path): bounds
  45 -> 29 ms/s, `p:sort+objs` 72 -> 55 ms/s, same objects hidden.
- Next measurement (built, not yet run): `pu:*` zones in
  `ParticleGroupUpdate` (pgrpprop.cpp, ~0.8 ms per frame, every concrete
  particle group in the level every frame).
- A load hang once at the briefing ("Continue"): game thread waiting on a
  semaphore, then no output at all (likely the IOP / SSD path); the next
  try loaded normally.

## Where it stands (2026-12-18, evening)

**2026-12-18 (all on hardware):** start room 39-40 fps (avgwork ~25 ms),
game data from the internal SSD, sound works.
- SSD: the PSBBN drive's exFAT partition (`OPL`, ata0p3) is `mass0:`;
  `OPL:/THIEF` holds a copy of the game data. USB modules load only when the
  SSD has no data (a USB mount during the first SSD write hung once).
- Sound: audsrv's EE callback thread runs at priority 96, below the game
  thread (64), so the IOP got ~20% of the data (distorted sound).
  `cPs2SndMixer::Init` raises it to 31. The user's monitor has no audio;
  listen on the TV. `tools/ps2/audio_test` is a stand-alone audsrv tone test.
- Heap: slab pages come in 256 KB chunks with a free page list
  (`ps2_alloc.c`); single 8 KB memaligns fragmented the heap so SIM.PCX
  (in-game menu) found no 300 KB block.
- Low-level UI: game-mode mouse poll dispatched only on change (~1.2 ms per
  frame through the command parser). Tweqs: TouchValue only for tweqs that
  ran; model tweqs set the model only when the name changes; a name->index
  cache in `objmodelGetIdx`. Sound re-propagation skipped while player,
  facing and source are unmoved (forced every 8 frames).
- World/VU: cell-point pool (portal.c), fans to VU1, lightmap-pass reuse,
  UCAB VIF writes, raw-vertex VU1 program (`PS2Vu1Lgd3d_Raw`).
- `!modelkeep 1` (keep the last unreferenced models loaded) drew torches
  wrong; off by default, cause unknown.
- The zone table was full at 128 (silently dropped zones); now 256.

## State on 2026-12-17, evening

**The training mission (`miss1.mis`) runs on the real PS2**: 3D world with
lightmap shadows, HUD, walking/jumping/crouching with both sticks, the
quick menu, and AI guards walking around. 31-32 fps in the start room
(19-20 on 2026-12-16, 8 before that), avgwork ~31 ms per frame; menus at
55-58 fps; ran several minutes without a crash. Scripts (`.osm`) are
skipped (see below), so mission logic does not run yet. Started over
ps2link, data on `mass:/THIEF`.

Open issues, in the order planned:
1. Performance. Measured in the start room (ms per second at ~32 fps,
   `[zone]` lines, name=ms/calls): Render Client ~600 of ~1000; world draw
   `p:draw` ~220-250 (`dr:trifanMTD` ~80, `l:material+gs` ~43, `dr:uv`
   ~31), objects `p:post` ~175-190 (torches ~0.75 ms draw each, MD models
   via r3d -> lgd3d at ~12 us per polygon), portal `p:traverse` ~90-100,
   `p:sort+objs` ~50, overlay `ov:present` ~24, Screen Manager ~24.
   The guard (`A merchant`, mesh, 345 polygons/256 vertices) costs ~3.2 ms
   per frame when visible: draw ~1.2, per-vertex lighting ~0.85 (`mm:light`),
   weighted vertices ~0.7 (`mm:wverts`).
   Measured late on 2026-12-17: MD models (torches, door) ~135/s, ~41
   polygons each, ~23 after backface culling; `r3_draw_poly` ~8.4 us per
   polygon; lgd3d flushes cost ~0.8 us per vertex in `vu_draw` (the CPU
   prepares 4 qwords per vertex), so a bigger `MAX_POLY_VERTS` (50 -> 256,
   kept) halved the flushes but saved no time. Portal traversal per frame:
   ~46 cells, ~360 portals, ~1000 cell vertices; `setup_cell` costs
   `r3_transform_block` ~1.15 us per vertex (~1.1 ms per frame) plus a
   ~9 us `Malloc` per cell; `PortalGetClipInfo` ~0.7 ms per frame.
   **Unverified (built, not yet run in the mission):** `r3_transform_block_proj`
   on VU0 macro mode (`libsrc/r3d/xfrmproj.c`, `g_ps2Vu0Xform`, default 1,
   `!vu0 0` switches back to the FPU loop). First check tomorrow: start-room
   `[zone]` (`p:cellxform`, `md:xformpts`) and a `!gsshot` with `!vu0 1` vs
   `!vu0 0` while standing still; if anything looks wrong, set the default
   to 0.
   Next: cell points from a per-frame pool instead of `Malloc`; MD/mesh
   models straight to VU1 (skip r3d per polygon); mesh lighting on VU0.
2. Thin bright cracks ("Durchschimmern") between polygons while moving,
   mostly in dark areas: T-junctions from portal clipping; check whether
   the frame is cleared to black.
3. Heap is at its limit in the mission (used ~17-18 MB, `brk` at the
   stack). See "Memory" below.
4. Slider pad navigation, briefing screen at 30 fps, memory-card saves,
   P4 scripts.
5. The thin blue flickering line at the bottom of the screen came from the
   Retro GEM's upscaling mode; gone in Direct Mode. Not a port bug.

Memory (32 MB EE RAM, 128 KB main stack at the top, heap below it):
- `-Os` for everything (`cmake/ps2.toolchain.cmake`), except
  `gs_backend.c` at `-O2` (menu 35 -> 58 fps). text 5.2 MB.
- `src/entry/ps2_alloc.c`: slab allocator for blocks <= 256 bytes
  (`--wrap=malloc,...`); newlib's per-block overhead cost 3-4 MB. On a
  failed large allocation it calls `Ps2LowMemory()` (gs_backend drops the
  1.2 MB canvas conversion cache) and retries.
- Config values 1 KB instead of 8 KB (`libsrc/config/config.c`, saved
  3.2 MB); command terminal 128 lines (`src/ui/cmdterm.c`, 1 MB).
- Resource cache client capped at 2 MB (`resman.cpp`); `ResMalloc`
  purges the shared cache and retries on failure (`defresm.cpp`);
  `Ps2PurgeResourceCache()` lets the texture loader do the same.
- Loading-screen dial frames are cropped and the full-screen frames
  released (`src/dark/drkdebrf.cpp`).
- gsKit one-shot queue 2 x 256 KB instead of 2 x 1 MB; `queue_reserve()`
  flushes early when a packet would not fit.
- OSM script modules are not loaded unless `ps2_osm_interpreter` is set
  (`osm32mod.cpp`): 1.2-1.4 MB each.
- The default resolution is 640x480 (`src/framewrk/init.cpp`).

Mission fixes (all verified on hardware):
- **Unaligned accesses**: the engine keeps x86 structures packed to 1 byte
  because they are stored that way in files (`Position` is 22 bytes,
  `limb`, `torso`, model data). The EE raises an address error instead.
  `src/entry/ps2_unaligned.c` installs a handler for causes 4/5 that
  emulates lh/lhu/lw/lwu/ld/sh/sw/sd/lwc1/swc1 (including in branch delay
  slots) and resumes; it counts by pc and $ra. ~30k emulations/s in the
  mission. Hot spots fixed in code: `limb_scaled_seg` (`motion.h`),
  `GetLengths` scale (`creature.cpp`), normal/pmap reads in
  `src/render/mlight.c`, `wrAlloc` 8-byte rounding (`wrloop.cpp`).
- **Texture manager hang**: `tmgr_load_texture` retried forever when a
  texture could not be loaded; it now gives up after 3 rounds, and
  `LegacyTextureLoad` reclaims queued textures and purges the resource
  cache before failing.
- **No shadows**: with `RGB_LIGHTING` the lightmaps are 32-bit; ones with
  more than 256 colours became CT32 and the lightmap pass (needs T8 for the
  luma CLUT) skipped them. They are now stored as grey T8 of their
  luminance (`g_ps2TexLumaFallback`).
- **Texture swimming**: per triangle the integer part of the smallest u/v
  is subtracted for repeating textures (`emit_vertices`).

Performance fixes on 2026-12-16 (all measured on hardware):
- Single-precision matrix library built with `MX_PS2_UNALIGNED`
  (`libsrc/matrix/matrixs.h`, packed/aligned(1) types -> lwl/lwr):
  unaligned traps 30k/s -> ~500/s. Also `md_norm2light` and model points
  in `mlight.c`.
- `cRoomPropAgent::PropagateBF` cleared its 64 KB room table on every
  call (~110/s, sound propagation and AI); it now clears only the rooms it
  touched (`m_Touched`): Room System 120 -> ~28 ms/s.
- Object shadow cache (`objlight.c`): a position change no longer drops
  the cache every frame; moved objects re-test at most every ~200 ms, and
  only if a 16-bit hash of the location changed (torches and their flame
  objects report an unchanged position every frame): ~190 -> ~35 ms/s.
- Out of memory: `ZipMalloc` (`zipstrm.cpp`, the in-game menu's 272 KB
  SIM.PCX) and `big_malloc` (`ps2_alloc.c`) purge the resource cache and
  retry. In the mission the heap swings 17.1-18 MB of ~20 MB.
- `invRendDrawUpdate` doesn't queue a state twice (no measurable effect).
- Floats instead of doubles in the world polygon path (`ptdrawhw.c`
  `scale_info`, `portdraw.c` `pt_mipreal`, `legacy_primitives.c`
  `lgd3d_zreal`) and `-fsingle-precision-constant` for lgd3d, r3d, md, mm,
  portal and render: no soft-float calls left in the hot functions; per
  world polygon ~185 -> ~117 us (15 fps).
- `emit_vertices` (gs_backend.c): colour via a precomputed table and only
  when it changes, hoisted constants: ~2 -> ~1.1 us per vertex.
- Async display blit: when a frame's own work takes over 22 ms,
  `present_frame` does not wait for vsync; a VBLANK_START handler starts the
  prepared CT32 -> CT16 blit packet on the GIF channel, and the next flush
  waits for it (`wait_blit`). Fast frames (menus) keep the old vsync wait.
  `ps2_async_blit 0` turns it off. Mission 15 -> 17 fps.
- `ResMaterialGet`/`ResMaterialUvScale`/`ResMaterialIsTerrain`
  (`material.cpp`) skip the resource lock when no materials are loaded
  (Thief Gold has none): ~11 us per draw call, 31-36 ms/s.
- **VU1 path** (`ps2_vu1 1`, default; `0` = the old gsKit queue):
  - The GS backend builds a VIF1 DMA chain (channel 1) in gsKit's one-shot
    queue buffers instead of the GIF queue: GIF data via VIF DIRECT
    (PATH2), texture uploads as REF tags with a DIRECT payload, a FLUSH
    before the first DIRECT after VU work, END tag with FLUSH; the flush
    waits until VIF1 is idle (`vs_kick`).
  - `libsrc/lgd3d/ps2/vu1_lgd3d.vsm` (assembled with `dvp-as` by CMake):
    triangle batches of up to 42 vertices in 1 or 2 passes; per pass an
    A+D state block (copied through) and a PACKED ST/RGBAQ/XYZF2 tag; VU1
    does ST = uv*q, the 12.4 X/Y, Z = (1-z)*2^24 and fog, then XGKICK
    (PATH1). Input/output double-buffered (BASE 8, OFFSET 203; outputs at
    414/700).
  - `legacy_primitives.c` sends fans/indexed triangles
    (`Ps2GsDrawLgd3d`) and world polygons with lightmap
    (`Ps2GsDrawLgd3dMT`, lightmap pass + texture pass) straight from lgd3d
    vertices, skipping `ModernConvertVertex` and `emit_vertices`.
  - Mission 17-18 -> 19-20 fps, ~50k VU vertices/s; looks identical.

Performance fixes on 2026-12-17 (all measured on hardware, start room):
- Async kick: the frame's VIF1 chain is started at present without
  waiting (`flush_queue_async`, `V.inflight`); `vs_sync()` waits before
  the CPU writes or frees texture/CLUT/strip memory.
- HUD overlay rows: `draw_canvas` remembers which rows held pixels
  (`g_ov`), and `RenderBackendClearOverlayPixels` zeroes only those
  (`ov:clear` 25-29 -> <2 ms/s).
- HUD shield cache: `cHPBar::DoDraw` groups its shield models
  (`invRendGroupBegin/End`); `flush_group` (inv_rend.c) draws a group into
  an off-screen GS render target (`Ps2GsTargetBegin/End/Draw`) only when
  its key (view, rects, models, zoom) changes and otherwise draws the
  cached sprite. Pitfalls found: lgd3d buffers polygons, so
  `lgd3d_render_flush()` must run before switching targets; the copy needs
  UV +0.5 texel; the box starts at a multiple of 15 rows (480 -> 448
  scale). Pixel-identical to direct drawing; `r:invrend` 160 -> 11 ms/s.
- `ObjPosUpdate`/`ObjPosUpdateUnsafe` (`objpos.cpp`) return early when
  position and facing are unchanged (torches, flames and smoke were placed
  every frame at the same spot, each time re-referenced and all position
  listeners run): Object system client 79 -> 26 ms/s.
- Disk particles (torch flames, smoke; `pgroup.c`): the 16 alpha levels
  are one 64x64 atlas (`alpha_atlas`, `lgd3d_hack_light_extra_uv`), so a
  group no longer flushes lgd3d (one GS draw) per particle: ~470 -> ~320 us
  per group.
- Mesh weighted vertices (`xformseg.c`): slerp from identity computes
  acos/sin(omega) once per chunk, caches the last 4 weights' matrices and
  transforms in blocks: ~1.1-1.4 -> ~0.7 ms per guard model.
- Overlay scan by DMA: `scan_rows_dma` streams the 600 KB HUD canvas into
  the scratchpad (toSPR, channel 9, 2 x 8 KB) and tests rows there; empty
  32-line strips are skipped (~2.5 -> ~0.75 ms per frame).
- `Ps2DarkRenderPresent` in a 3D scene skips the display device's visible
  compatibility buffer (presented by `PageFlip` after the overlay; the
  screen manager leaves it empty). It still checks it every 32nd frame and
  presents it every frame once it ever held pixels (logs `[gs] visible
  canvas holds pixels`). Its `vs_sync()` stalled the CPU until VU1/GS
  finished every frame: 26-27 -> 31-32 fps. `draw_canvas` now syncs only
  when it writes a strip.

Diagnostics (TEMP, remove before release): `[perf]`/`[heap]`/`[tex]`/
`[stack]` per second from `gs_backend.c`; `[zone]` ms per loop client
every 5 s and `[ua]` top 16 every 10 s (`src/entry/ps2_watchdog.c`,
`libsrc/darkloop/loopdisp.cpp`); a watchdog thread prints `[wd]` lines
(thread state, GIF/DMA registers, last loop client) when frames stop;
`[res]` prints in resman/resimage/respall; `PCXDBG` in pcx.cpp.
`h/ps2zone.h` (`PS2_ZONE_BEGIN/END/LAP`) adds named zones to the `[zone]`
lines; on PS2 `CTIMER_*` (`src/render/ctimer.h`) feed them too. Zones
exist in portal.c (`p:*`), rendloop.c (`r:*`), rendobj.cpp (`o:*`),
md/render.c (`md:*`), inv_rend.c, roompa.cpp, psndinst.cpp, objlight.c
(also a `[shadow]` list of objects re-testing lights every 5 s), mm
(`mm:*`), md (`md:pgon*`), lgd3d (`l:flushpolys`), portal traversal
(`p:select/explore/clipinfo/addregion/cell*`), gs_backend.c (`ov:*`, `gs:*`). Each zone call site
keeps its table slot (`Ps2ZoneAddAt`), so zones in loops are cheap.
`[objcost]` (rendobj.cpp: the 14 most expensive objects, light/draw us)
and `[poscost]` (objpos.cpp: objects reporting position changes) every
5 s; `[inv] group redrawn` when the HUD shield cache redraws.

Command channel (TEMP, `src/entry/ps2_cmdchan.cpp`, only when started
from `host:`): the game polls `host:ps2cmd.txt` every 500 ms;
`tools/ps2/ps2cmd.sh 'cmd' ...` writes a new batch (first line `#seq`).
Lines are engine commands (`CommandExecute`) or `!wait ms`,
`!pad names [ms]`, `!stick lx ly rx ry [ms]`, `!release`, `!shot`
(canvas -> `host:shot.ppm`), `!gsshot` (GS draw buffer ->
`host:gsshot.ppm`, ~2 s), `!tgtshot`, `!hudcache 0|1`, `!ovscan 0|1`,
`!vu0 0|1`, `!fan`, `!mtreuse`, `!ucab`, `!vuraw`, `!mousepoll`,
`!modelkeep`, `!sndskip`, `!sndtone`, `!wbounds` (all 0|1), `!sleep ms`, `!spin ms`,
`!padclose`, `!spinpause n`, `!rele 0|1` (see the file's header).
Never write raw DMAC registers: D_CTRL 0 stops all DMA and hangs the PS2.
`ps2client execee host:thief.elf iopreset` resets the IOP as a stand-alone
boot would (no network afterwards).
Cheats such as `add_hp -5` need `txm_toggle 1000` first (the cheat code is
1000 because `getenv("USER")` is NULL on the PS2). The user navigates the
menus; drive the game only once they report being in the mission.
GS local->host reads must cover whole qwords: `dump_vram` reads full
`fbw*64`-wide, 32-row strips (a 207-pixel width hung the console).
To find a hang: build the suspect libraries with `-finstrument-functions`;
the hooks in `ps2_watchdog.c` keep a ring of the last 64 entries/exits and
the watchdog prints it (decode with addr2line).

Earlier fixes (menu stage), all verified on hardware:

Paths and files (`libsrc/platform/platform_ps2.cpp`, `src/entry/ps2_main.cpp`,
`src/framewrk/contentctx.cpp`, `libsrc/cpptools/filesystem.cpp`):
- Joins are aware of device roots (`host:` + `X` = `host:X`). Retail
  `install.cfg` Windows paths are remapped onto the data root.
- `filesystem.cpp` treats `<device>:` prefixes as absolute on
  `DARK_PLATFORM_PS2` (`HasDeviceRoot` / `IsAbsolutePath` / `AbsolutePath`);
  POSIX `fs::path("host:RES/").is_absolute()` is false.
- `stat()` returned mode 0777 without type bits: libcglue reads the old
  `FIO_SO_*` bits while iomanX/BDM report `FIO_S_*`. So nothing was a
  directory, the `.crf` resources were never found ("Cannot find GUI font")
  and the object system crashed later. Fix: load `iomanX` + `fileXio` and
  call `fileXioInit()` (`cmake/ps2_irx.cmake`, link `fileXio`).
- `cdrom0:` answers `stat()` without a disc; `HasGameData` reads `DARK.GAM`,
  and `host:`/`cdrom0:` are tried only after 10 s of BDM retries.
- The ROM FILEIO falls through from remove into mkdir (empty
  `togame.cow` etc.): `InitIop` calls `sbv_patch_fileio()`.
- FAT on BDM commits the size only on close: both logs open, append and
  close per line.
- `target_link_libraries(... debug ...)` is a CMake keyword; now `-ldebug`.
- `ps2_main` shows a boot status screen (ps2sdk `init_scr`).

GS backend (`libsrc/lgd3d/ps2/gs_backend.c`):
- **PRIM in REGLIST packets:** the GIF only applies a tag's PRIM field
  (PRE=1) in PACKED mode. All draws use REGLIST, so nothing (not even the
  clear) was drawn. `set_prim()` writes PRIM via A+D before every draw.
- `gsKit_heap_alloc(qsize, bsize)` sizes exclude the GIF tag qword; too
  large a size left stale qwords that hung the GIF (`clear_rect`).
- `G.gs->OffsetX/Y` are already 12.4 fixed point: XYZ = `x * 16 + OffsetX`.
- Context-1 environment set explicitly at open (XYOFFSET, SCISSOR,
  PRMODECONT, COLCLAMP, FBA, PABE); CLAMP and TEXFLUSH before texture
  sprites.
- The engine opens 800x600 and switches the menus to 640x480; the canvas
  scale now follows the canvas size.
- Output path: draw to the CT32 buffer, then copy to the CT16 display
  buffer. `ps2_display_direct 1` shows the draw buffer itself (flickers).
- Known: 480 lines are squeezed into 448 (the 480p mode is 640x448).
- `flush_queue` waits for the GIF DMA (`dmaKit_wait`): `gsKit_queue_exec`
  only starts it, and strip buffers reused right after showed wrong rows.
- Canvas presents: rect flushes outside 3D scenes are deferred to the end
  of the frame (one present per frame, no cursor flicker). Opaque 16-bit
  canvases keep a CT32 copy; only rows whose checksum changed are
  converted (split 2 KB lookup tables at gamma 1.0, UCAB writes). Menu:
  ~55-57 fps on hardware, was 3.

Input (`libsrc/input/ps2_gamepad.cpp`): pad setup is a non-blocking state
machine. The old code busy-waited for the mode change and then took the
EXECCMD state after `padSetActAlign` for a disconnect, so it reconfigured
every frame (27 ms per frame, menu at 18 fps until the first hover).

Menus on PS2 (`src/ui/buttpanl.cpp`): D-pad and left stick step between
the buttons of every live button list (`ButtonListNavTargets` in
`libsrc/gadget/uibutton.c`, so option tabs and sub-panels count) by
placing the hidden mouse cursor on them; Cross clicks, Circle/Start back.
The right stick still moves a visible cursor. Sliders are not reachable by
D-pad yet.

File writes on PS2 devices: creating/closing a file on FAT over BDM costs
~0.3-1.6 s. The user settings store (`PlatformWriteUserUInt`) is cached
in RAM and only written on change (the options exit took 11 s), and
`PlatformFileCacheBegin/PlatformCachedFopen/PlatformFileCacheEnd` collect
the two `user.bnd` writes on options exit into one, written only if it
changed (3.2 s -> 0.1 s).

Measuring: `[perf]` lines from `gs_backend.c` (TEMP) print per-second
present counts and times. EE cycle counter: `mfc0 $9` (294.912 MHz).
COP0 EPC in an INTC/alarm handler is the kernel's, so PC sampling does not
work, and a `-pg` (libprofglue) build crashed at start (jump to 0).

## Testing on the real PS2

1. Format a USB stick as FAT32 (exFAT also works through bdmfs_fatfs).
   Create `THIEF/` on it.
2. Copy the user's Thief Gold install into `THIEF/`, then add `thief.elf`.
   Leave out what the PS2 can't use: `MOVIES/` (movies are skipped for
   now), `GOODIES/`, `MAKING/`, and the Windows files (`*.exe`, `*.dll`,
   `LGVID.AX`, `*.ico`, `*.pdf`, `*.txt`, `README.WRI`, `*.vdf`,
   `unins000.dat`, `ddfix.ini`, `page001.pcx`, `Steam_install.cfg`,
   `SCHEMA.ZIP`). Keep every `.cfg`, `.bnd`, `.res`, `.mis`, `.osm`,
   `motiondb.bin`, `DARK.GAM`, `USER.*`, `RES/` and `SAVES/`.
3. Start `thief.elf` from the stick with wLaunchELF, or from any ELF
   launcher. `ps2_main` searches for data in this order:
   - `game_path=`
   - `mass0:/THIEF` through `mass3:/THIEF` (USB, and the SSD through
     ata_bd if it is FAT/exFAT)
   - `host:`
   - `cdrom0:`
4. Logs:
   - `darkengine-diagnostics.log` is written to the data root; read it back
     on the PC.
   - For live `printf` output, use ps2link/ps2client over Ethernet, if a
     network adapter is available.
   - `docs/ps2-port.md` section 6 lists the on-hardware benchmarks
     (ptbench, io_bench) and what to compare.

## Testing over Ethernet (ps2link)

The console has the original network adapter. Set up 2026-12-15:
- Stick: `PS2LINK/PS2LINK.ELF`, built by `tools/ps2/build_ps2link.sh` with
  `192.168.178.250 255.255.255.0 192.168.178.1` compiled in. The release
  ELF ignores `IPCONFIG.DAT` when started from USB (wLaunchELF resets the
  IOP first, so `mass:` is gone) and uses 192.168.1.10. An unpacked
  ps2link does not boot from wLaunchELF; it must be ps2-packer'd.
- The user starts PS2LINK.ELF with wLaunchELF once per power-on.
- `tools/ps2/run_ps2link.sh` resets the PS2 to ps2link, runs
  `build-ps2/thief.elf` as `host:thief.elf` and prints its console output
  (copy in `build-ps2/ps2link-last.log`). Game data stays on `mass:/THIEF`.
- When argv[0] starts with `host`, `ps2_main` skips the IOP reset and
  ps2dev9, so ps2link's network modules survive, and stdout is not moved
  into `ps2-stdout.log`.
- Not verified yet: on the USB boot `ps2dev9` reported FAILED (result 1),
  so DEV9/the adapter may not be detected.

## After it boots

- Memory-card saves (`mc0:`): savegames and also the game configuration
  (`user.bnd`, `*.usr` user settings, changed `.cfg` values), which now go
  to the data root. Keep writes to changed content only (see above).
- Read data only from `cdrom0:`.
- The ISO builder: asset baking, SYSTEM.CNF, ISO9660 layout, PSBBN install.
- IPU movie player.
- P4 script modules: static recompilation of the x86 `.osm` files.
