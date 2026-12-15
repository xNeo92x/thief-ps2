#!/usr/bin/env bash
# Build ps2link with this network's address compiled in.
#
# ps2link reads IPCONFIG.DAT only from its own folder, and wLaunchELF resets
# the IOP (dropping the USB drivers) before starting it, so from a USB stick
# it always falls back to its built-in default. This bakes our address in.
#
#   tools/ps2/build_ps2link.sh     # -> build-ps2/ps2link/PS2LINK.ELF
#
# PS2_IP / PS2_NETMASK / PS2_GW override the address. Needs git and ps2dev.
set -eu
PS2_IP="${PS2_IP:-192.168.178.250}"
PS2_NETMASK="${PS2_NETMASK:-255.255.255.0}"
PS2_GW="${PS2_GW:-192.168.178.1}"
export PS2DEV="${PS2DEV:-$HOME/ps2dev}"
export PS2SDK="${PS2SDK:-$PS2DEV/ps2sdk}"
export PATH="$PS2DEV/bin:$PS2DEV/ee/bin:$PS2DEV/iop/bin:$PS2SDK/bin:$PATH"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$ROOT/build-ps2/ps2link-src"
OUT="$ROOT/build-ps2/ps2link"

[ -d "$SRC/.git" ] || git clone --depth 1 https://github.com/ps2dev/ps2link.git "$SRC"
cd "$SRC"
git checkout -- include/globals.h ee/ps2link.c
sed -i "s|^#define DEFAULT_IP .*|#define DEFAULT_IP      \"$PS2_IP\"|;
        s|^#define DEFAULT_NETMASK .*|#define DEFAULT_NETMASK \"$PS2_NETMASK\"|;
        s|^#define DEFAULT_GW .*|#define DEFAULT_GW      \"$PS2_GW\"|" include/globals.h
# A 15-character address trips -Werror=stringop-truncation with length 15.
sed -i '/readDefaultIpConfig/,/^}/ s/, 15);/, 16);/' ee/ps2link.c
make clean >/dev/null
make ee >/dev/null

# The unpacked ELF loads at 0x94868, on top of wLaunchELF's loader, and does
# not start; the packed one boots through a stub at 0x1d00000. ps2-packer
# opens "./<name>-packer.so", so it has to run from its module folder.
mkdir -p "$OUT"
PACKER="$PS2DEV/share/ps2-packer"
(cd "$PACKER/module" && ps2-packer -p lzma -s "$PACKER/stub/lzma-1d00-stub" \
   "$SRC/ee/ps2link.elf" "$OUT/PS2LINK.ELF" >/dev/null)
ls -l "$OUT/PS2LINK.ELF"
