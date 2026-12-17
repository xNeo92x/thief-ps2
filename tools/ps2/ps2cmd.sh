#!/usr/bin/env bash
# Send commands to thief.elf running over ps2link (tools/ps2/run_ps2link.sh).
#
# The game reads host:ps2cmd.txt (this file in the build folder) twice a
# second and runs each new batch once; see src/entry/ps2_cmdchan.cpp.
#
#   tools/ps2/ps2cmd.sh 'add_hp -3'                     # engine command
#   tools/ps2/ps2cmd.sh '!stick 0 1 0 0 2000'           # walk forward 2 s
#   tools/ps2/ps2cmd.sh '!pad cross 200' '!wait 1000' 'add_hp 0'
#   tools/ps2/ps2cmd.sh < script.txt                    # one line per command
#
# Results appear as "[cmd]" lines in the ps2link output.
set -eu
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
DIR="${BUILD_DIR:-$ROOT/build-ps2}"
OUT="$DIR/ps2cmd.txt"
# Batch number: milliseconds, kept below 2^31 (the EE's long is 32 bits).
SEQ=$(( $(date +%s%3N) % 2000000000 ))
{
   echo "#$SEQ"
   if [ $# -gt 0 ]; then
      printf '%s\n' "$@"
   else
      cat
   fi
} > "$OUT.tmp"
mv "$OUT.tmp" "$OUT"
echo "batch $SEQ -> $OUT"
