# Thief Gold for PlayStation 2

A source port of the Dark Engine to the PlayStation 2 (Emotion Engine,
R5900), running *Thief Gold* on real hardware. It is based on
[dima424658/darkengine](https://github.com/dima424658/darkengine)
(branch `ai-rework`, commit `2d6c131`), a restoration of the historical
Dark Engine sources for Windows, macOS, Linux and Android. The original
README of that project is kept in
[docs/darkengine-upstream-readme.md](docs/darkengine-upstream-readme.md).

The repository contains no game data. You need your own, legally obtained
copy of *Thief Gold*.

> **Development disclosure:** this port is developed with the help of an AI
> coding assistant (Claude). A human maintainer directs the work, tests
> every build on a real PS2 and decides what is accepted.

## Status (December 2026)

Tested only on a real PS2 (internal SSD, Retro GEM HDMI, original network
adapter), not in an emulator.

| Area | State |
|---|---|
| Boot, data from the internal SSD, USB (`mass:/THIEF`) or `host:` | works |
| Main menu, options, mission briefing | works, 55-60 fps |
| Menu navigation with the pad (D-pad, stick, Cross/Circle) | works, sliders not yet |
| Training mission: 3D world, lightmap shadows, HUD | works; mostly 54-60 fps, 42-49 in the most expensive scenes |
| Movement, jumping, crouching, climbing, inventory, map, AI | works |
| Bow with the pad: L2 raises it, R2 draws, releasing R2 shoots | works |
| Aim assist for the bow | works |
| Mission scripts (`.osm`, x86 code) | run in an x86 interpreter |
| Training mission from start to end (voice-overs, doors, sword, bow, items, rope) | plays through |
| End of a mission (debrief screen) | works |
| Sound and speech | works (software mixer over audsrv) |
| Movies | skipped |
| Saves to memory card | not yet |

Known problems:

- Restarting the mission from the in-game menu crashed, and the game could
  not quit cleanly. Both are fixed in the source (build 376), but build 376
  has only reached the main menu on the console so far.
- Bright edges between polygons while moving, mostly in dark rooms. Two
  causes are fixed in build 376, not yet tested on the console.
- Short hitches when objects are created or deleted, a sound starts or a
  script runs long: 0-7 frames per minute over 50 ms in the last run
  (before: 26).
- The EE has 32 MB for code, data and heap. In the mission only 0.4-1.3 MB
  stay free, in many pieces.
- Water textures vanished in rectangular blocks for a moment in an early
  run; not seen again, but not explained either.

### How it works

- **Graphics**: `libsrc/lgd3d/ps2/gs_backend.c` implements the engine's
  render backend on the Graphics Synthesizer:
  - Each frame is one VIF1 DMA chain to VU1. The microprograms
    (`libsrc/lgd3d/ps2/vu1_lgd3d.vsm`) transform, project and light
    polygons and kick them to the GS.
  - World polygons are baked once per cell into records and drawn by
    reference.
  - Models are drawn from baked lists; creature meshes take a VU0/VU1
    path.
  - Particles are GS sprites.
  - The cell transform, clip codes and mesh lighting run on VU0.
  - Textures are stored as 8-bit palettized (PSMT8 + CLUT) and kept in a
    VRAM cache. Lightmaps are applied in a second pass through their
    luminance.
  - The frame is drawn into a 32-bit buffer and copied to a dithered
    16-bit display buffer. Output is 480p for the Retro GEM, or NTSC/PAL.
- **Scripts**: the mission logic is the original x86 code in the `.osm`
  modules. `libsrc/script/osm_emu` decodes it once into blocks of simple
  operations and interprets those, with paged guest memory and the engine's
  script services bridged to the port.
- **Platform**: `libsrc/platform/platform_ps2.cpp` covers files on
  `mass:`/`host:`/`cdrom0:`, timers, user settings and logs. The game's
  `.crf` archives are read through own block buffers instead of stdio, and
  by an own IOP module (`src/entry/iop/`) that knows their sectors, so
  seeks cost nothing.
  `libsrc/input/ps2_gamepad.cpp` reads the pad, and
  `libsrc/sound/ps2_audsrv.cpp` mixes sound. Long sounds play from small
  ring buffers.
- **Memory**: `src/entry/ps2_alloc.c` is a small-block allocator. Many
  engine tables were shrunk and caches capped to fit 32 MB.
- **Packed structures**: the engine stores many structures packed to
  1 byte, as they are in mission and save files. The EE cannot load
  misaligned words, so `src/entry/ps2_unaligned.c` emulates those
  accesses in an exception handler. Hot spots are fixed in the code.

The design, measurements and optimization plan are in
[docs/ps2-port.md](docs/ps2-port.md).

## Building (Linux)

You need the [ps2dev](https://github.com/ps2dev/ps2dev) toolchain
(ps2sdk, gsKit), CMake, Ninja and bison.

```sh
git submodule update --init --recursive
PS2DEV=~/ps2dev tools/ps2/build_ps2.sh      # -> build-ps2/thief.elf
```

A Windows build recipe is in `tools/ps2/build_ps2.ps1` and
[docs/ps2-port.md](docs/ps2-port.md).

Large parts of the port can be tested without a console. `tools/ps2/pctests/run.sh`
compiles its sources for the PC and checks them against the original code, in
about 40 seconds. [tools/ps2/README.md](tools/ps2/README.md) describes the tests
and the analysis tools.

## Running on a PS2

1. Format a USB stick as FAT32 or exFAT and create a `THIEF/` folder on it.
   On a PS2 with an internal drive set up by the PSBBN Definitive Project,
   the exFAT partition (`OPL`) also works and is found as `mass0:`.
2. Copy your *Thief Gold* installation into `THIEF/` and add `thief.elf`.
   You can leave out `MOVIES/`, `GOODIES/`, `MAKING/` and the Windows-only
   files (`*.exe`, `*.dll`, `*.ico`, `*.pdf`, `*.txt`, ...). Keep every
   `.cfg`, `.bnd`, `.res`, `.mis`, `.osm`, `motiondb.bin`, `DARK.GAM`,
   `USER.*`, `RES/` and `SAVES/`.
3. Start `thief.elf` with wLaunchELF or another ELF launcher.

The game looks for its data in `game_path=`, then `mass0:/THIEF` to
`mass3:/THIEF`, `host:` and `cdrom0:`. A log, `darkengine-diagnostics.log`,
is written next to the data.

For development, the console can run builds over Ethernet with ps2link:
`tools/ps2/build_ps2link.sh` builds a ps2link with a fixed IP address, and
`tools/ps2/run_ps2link.sh` resets the PS2, starts `build-ps2/thief.elf`
and prints its console output.

## Goal

A tool that takes your own copy of *Thief Gold* and builds a bootable
`.iso` with baked assets, to be installed to the PS2's internal drive with
the PSBBN Definitive Project and started from there (data from `cdrom0:`,
saves on the memory card). See section 5a of
[docs/ps2-port.md](docs/ps2-port.md).

## Legal

This repository contains and modifies Dark Engine source code that comes
from the unauthorized 2010 source leak. That code remains copyrighted and
was never released under an open-source license. The repository exists
for preservation and research. It contains no retail game assets. Use the
game data of your own legally acquired copy.

Contributors license only their own original additions and modifications.
No rights are claimed in the underlying Dark Engine source or other
third-party material.
