# Tools for the PS2 port

| | |
|---|---|
| `build_ps2.sh`, `build_ps2.ps1` | build `build-ps2/thief.elf` (Linux, Windows) |
| `build_ps2link.sh` | build ps2link with a fixed address, for the USB stick |
| `run_ps2link.sh` | start `thief.elf` on the PS2 over Ethernet and show its output |
| `ps2cmd.sh` | send commands to the running game (`src/entry/ps2_cmdchan.cpp`) |
| `pctests/` | tests that run on a PC, without a console |
| `analysis/` | evaluate logs, pictures, the program and the game's own files |
| `audio_test/`, `io_bench/` | small stand-alone programs for the PS2 |
| `analyze_*.py`, `bench_compare.py` | asset statistics and benchmark comparison |

None of these files contain game data. Tests and tools that need some read
your own copy, `~/thief_gold` or the folder in `THIEF_DATA`. Never commit what
they write (level geometry, sounds, pictures).

## PC tests

```sh
tools/ps2/build_ps2.sh            # once: two headers are generated there
tools/ps2/pctests/run.sh          # all tests, about 40 seconds on 16 threads
tools/ps2/pctests/run.sh rays aim # some of them
```

Needed: gcc, zlib, SDL3 and libvorbis for the PC, python3, numpy (only
`lightmaps`). Everything is written to `build-ps2-tests/`: one log per test,
and the programs, which can be started again with other arguments. Without game
data the last six tests are skipped.

The tests compile the port's own sources for the PC, with the PS2 code paths
(`cc.sh`) and mostly with the address and undefined behaviour sanitizers.
"Old" means commit `8ed88d8`, the last one before builds 371-376; it is read
from the git history, so a shallow clone is not enough.

| Test | What it checks |
|---|---|
| `aim` | `ps2aim.h`: 200,000 bow shots against stepped physics, then a model of a person with a stick, with and without the aim assist |
| `sky` | `ps2sky.h`: every point of the screen is covered by exactly one face of the sky, with the right texture coordinates |
| `fastfile` | the IOP module `fastfile.c` on a simulated, fragmented drive: 360,000 reads |
| `mixer` | `ps2_mix.h` and the ADPCM decoder against the loops they replaced, bit for bit |
| `alloc` | `ps2_alloc.c` on simulated heaps of 28 MB, 3 MB and 700 KB (8 million steps, also when memory runs out), and the course of a mission |
| `levelmem` | the level's memory in 64 KB chunks (`wrloop.cpp`) |
| `widen` | `ps2_widen` (`ptdrawhw.c`): widened polygons never get smaller |
| `donors` | the property donor cache against a plain search, while objects and links change |
| `fuzz` | the script interpreter against its slow, exact path: 600,000 random programs |
| `input` | the input binder, old against new, with random commands, every stick position and 180,000 key and button events in the game's layout |
| `dirs` | folder lists and path conversion, old against new |
| `archive` | every entry of the `.crf` archives by checksum, with the drive module missing, working and failing at times; streams and loads mixed |
| `sound` | archive, streams, decoder, ring and mixer together, against a plain decoder |
| `scripts` | all script modules (`.osm`) in the fast and the slow interpreter |
| `rays` | ray and sphere casts in six levels, old against new, with the rounding of the EE |
| `cracks` | gaps between polygons in random views (a measurement, it cannot fail) |
| `lightmaps` | which lightmap corners the GS would read from a neighbour |

A test for new code: a program in `pctests/`, a function `t_name` in `run.sh`
and its name in `FREE` or `DATA`. Then put an error into the new code once and
see whether the test notices it; all but `cracks` and
`lightmaps`, which measure, passed that check.

`pctests/levels.py` also stands alone: it lists lightmaps over 64 texels and
T-junctions of a level.

## Analysis

Each program prints its usage without arguments.

| | |
|---|---|
| `runlog.py` | a run's console output: frame rate per 10 s, zones, what the long frames consist of |
| `gsshot.sh` | run commands in the game and store the GS picture as PNG (compare toggles with it) |
| `holes.py` | single wrong pixels in such pictures |
| `calls.py` | which functions of `thief.elf` still use software doubles, or call a given function |
| `objects.py` | objects and archetypes of a mission with all inherited properties |
| `mesh.py` | the parts of the creature meshes |
| `rep.py` | exact text replacements that keep a file's line ends (most sources have CRLF) |
