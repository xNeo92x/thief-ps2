#!/usr/bin/env bash
# Builds thief.elf for the PlayStation 2 on Linux (tested target: CachyOS/Arch).
#
# Needs: ps2dev toolchain (PS2DEV set, or /usr/local/ps2dev), cmake >= 3.24,
# ninja, bison, git.  On CachyOS:
#   sudo pacman -S --needed base-devel cmake ninja bison git
#   # ps2dev: either the release tarball
#   #   https://github.com/ps2dev/ps2dev/releases (ps2dev-ubuntu-latest.tar.gz)
#   # extracted to /usr/local/ps2dev, or built from source with its build-all.sh.
#
# Usage: tools/ps2/build_ps2.sh [build-dir] [Release|Debug|RelWithDebInfo]
set -euo pipefail

src="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
build="${1:-$src/build-ps2}"
config="${2:-Release}"

export PS2DEV="${PS2DEV:-/usr/local/ps2dev}"
export PS2SDK="${PS2SDK:-$PS2DEV/ps2sdk}"
export GSKIT="${GSKIT:-$PS2DEV/gsKit}"
export PATH="$PS2DEV/bin:$PS2DEV/ee/bin:$PS2DEV/iop/bin:$PS2SDK/bin:$PATH"

if [ ! -x "$PS2DEV/ee/bin/mips64r5900el-ps2-elf-gcc" ]; then
   echo "ps2dev toolchain not found at $PS2DEV (set PS2DEV)" >&2
   exit 1
fi

# Third-party libraries are git submodules (zlib, libpng, ogg, vorbis,
# squirrel, tracy).  Fetch them if this is a fresh clone.
if [ -d "$src/.git" ] && [ ! -f "$src/3rdparty/zlib/CMakeLists.txt" ]; then
   git -C "$src" submodule update --init --recursive
fi

if [ ! -f "$build/CMakeCache.txt" ]; then
   cmake -S "$src" -B "$build" -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE="$src/cmake/ps2.toolchain.cmake" \
      -DCMAKE_BUILD_TYPE="$config"
fi
cmake --build "$build" --target thief2 -- -k 0
ls -l "$build/thief.elf"
"$PS2DEV/ee/bin/mips64r5900el-ps2-elf-size" "$build/thief.elf"
