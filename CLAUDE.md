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

Last Windows build: it links with 0 errors.
- text 7.8 MB, data 0.4 MB, bss 7.3 MB.
- About 1,500 `-Wdouble-promotion` warnings. Doubles are soft-float on
  the EE, so they are worth cleaning up in hot paths later.

## Where it stands (2026-12-15)

The ELF was booted in PCSX2 2.8.2 using hostfs, with the data root at
`host:`. That run reached:

- IOP reset and the embedded IRX modules loaded. In PCSX2, `ps2dev9` and
  `ata_bd` fail because DEV9/HDD is off; that is expected.
- The data root was found and cfg/bnd files were read.
- The audsrv mixer started and the GS switched to 480p.
- **It stops at `GameInitGUI`**: `Assertion: Cannot find GUI font` in
  `src/ui/uigame.cpp`. The font is `intrface\smalfont`, which lives in
  `RES/intrface.crf`, and no `.crf` is ever opened.

Fixed so far, in `libsrc/platform/platform_ps2.cpp`, `src/entry/ps2_main.cpp`
and `src/framewrk/contentctx.cpp`:

- Joins are aware of device roots: `host:` + `X` gives `host:X`, not
  `host:/X`.
- Retail `install.cfg` Windows paths (`C:\...\Thief Gold\RES`) are remapped
  onto the data root. contentctx publishes the mapped `resname_base`, which
  now reads `host:RES`.
- `PlatformResolvePath` leaves relative paths relative, as desktop does.
  `chdir()` to the data root works: the cwd is `host:/`, and relative
  stat/opendir/std::filesystem calls all work.

**Next suspect, not yet verified:** the code in
`libsrc/cpptools/filesystem.cpp` probably doesn't handle PS2 device roots.

- `fs::path("host:RES/").is_absolute()` is false on POSIX.
- So `cFilePath::GetFullPath` / `MakeFullPath`, called from
  `cDirectoryStorage::SetParent` in `libsrc/namedres/storedir.cpp`, likely
  prepend the cwd and produce `host:/host:RES/`.
- `AddRelativePath` and `cFileSpec::IsRelativePath` probably have the same
  problem.
- Fix: on `DARK_PLATFORM_PS2`, treat `<device>:` prefixes as absolute in
  those helpers.
- Verify by printing `m_pFilePath` in `cDirectoryStorage::SetParent` and the
  name built in `StreamExists`.

Other things seen in the PCSX2 log:

- `remove`/`mkdir` on `host:` returned "Unknown device 'host'". Because of
  that, the `togame.cow` cleanup created a directory. This is a PCSX2 HLE
  quirk; recheck it on real hardware against `mass0:`.
- Temporary debug output to remove once it works:
  - The `[ps2] probe` and `[ps2] cwd` blocks in `src/entry/ps2_main.cpp`.
  - The `[ps2] gui_font` printf in `src/ui/uigame.cpp`.

## Testing on the real PS2

1. Format a USB stick as FAT32 (exFAT also works through bdmfs_fatfs).
   Create `THIEF/` on it.
2. Copy the user's whole Thief Gold install into `THIEF/`. `MOVIES/` is
   optional, because movies are skipped for now. Then add `thief.elf`.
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

## After it boots

- Memory-card saves (`mc0:`).
- Read data only from `cdrom0:`.
- The ISO builder: asset baking, SYSTEM.CNF, ISO9660 layout, PSBBN install.
- IPU movie player.
- P4 script modules: static recompilation of the x86 `.osm` files.
