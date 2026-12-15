#!/usr/bin/env bash
# Run build-ps2/thief.elf on a real PS2 over Ethernet with ps2link.
#
# On the PS2: start PS2LINK/PS2LINK.ELF (wLaunchELF) once per power-on; its
# IPCONFIG.DAT holds the console's address. Game data stays on the USB stick
# (mass:/THIEF); only the ELF comes over the network via host:.
#
#   tools/ps2/run_ps2link.sh            # reset the PS2 to ps2link, run, show output
#   tools/ps2/run_ps2link.sh reset      # only send it back to ps2link
#
# PS2_IP overrides the console address, BUILD_DIR the folder that holds
# thief.elf (default build-ps2). Output is printed and also saved to
# <build dir>/ps2link-last.log. Ctrl+C stops listening (the game keeps running).
set -u
PS2_IP="${PS2_IP:-192.168.178.250}"
PS2DEV="${PS2DEV:-$HOME/ps2dev}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CLIENT="$PS2DEV/bin/ps2client"

[ -x "$CLIENT" ] || { echo "ps2client not found at $CLIENT (set PS2DEV)" >&2; exit 1; }
cd "${BUILD_DIR:-$ROOT/build-ps2}" || exit 1

if ! ping -c1 -W2 "$PS2_IP" >/dev/null 2>&1; then
   echo "PS2 at $PS2_IP does not answer. Is PS2LINK.ELF running?" >&2
   exit 1
fi

# A running game ignores reset only if it hung hard; then power-cycle the PS2.
"$CLIENT" -h "$PS2_IP" -t 5 reset >/dev/null 2>&1
[ "${1:-}" = "reset" ] && exit 0
sleep 3

# ps2client must keep running: it serves host: (the ELF) and prints the
# console output sent by udptty.
"$CLIENT" -h "$PS2_IP" execee host:thief.elf 2>&1 | tee ps2link-last.log
