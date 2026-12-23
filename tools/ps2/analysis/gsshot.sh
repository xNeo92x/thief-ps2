#!/usr/bin/env bash
# gsshot.sh NAME [CMD...]: runs commands in the game (see ps2cmd.sh), takes a
# picture of the GS draw buffer (!gsshot) and stores it as NAME.png in the build
# folder. Needs the game started with run_ps2link.sh and python-pillow.
#
#   tools/ps2/analysis/gsshot.sh wr0 '!wr 0' '!wait 300'
set -eu
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
DIR="${BUILD_DIR:-$ROOT/build-ps2}"; PPM="$DIR/gsshot.ppm"
NAME=$1; shift
[ -e "$PPM" ] || : > "$PPM"
touch -d '1 minute ago' "$PPM"; before=$(stat -c %Y "$PPM")
"$ROOT/tools/ps2/ps2cmd.sh" "$@" '!gsshot' > /dev/null
# 640 x 448 pixels of 3 bytes and the header; the file arrives in pieces
for _ in $(seq 60); do
   sleep 0.5
   if [ "$(stat -c %Y "$PPM")" != "$before" ] && [ "$(stat -c %s "$PPM")" = 860175 ]; then
      sleep 0.3
      python3 -I -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])' "$PPM" "$DIR/$NAME.png"
      echo "$DIR/$NAME.png"; exit 0
   fi
done
echo "no picture within 30 s" >&2; exit 1
