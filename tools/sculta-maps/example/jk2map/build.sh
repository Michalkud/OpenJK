#!/bin/sh
# Build zz_falcon.pk3 (map "falcon"). The game's own pk3s are only read.
# usage: ./build.sh     PANELS=plate ./build.sh  (the browser's plain plate instead of the kejim panels)
set -e
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
Q3MAP2=$HERE/../../tools/q3map2-src/netradiant-custom/install/q3map2
GAME="$HOME/Library/Application Support/OpenJO"
OUT=$HERE/build
rm -rf "$OUT/fs"
PYTHONDONTWRITEBYTECODE=1 "${PYTHON:-/opt/homebrew/opt/python@3.11/bin/python3.11}" "$HERE/make.py" "${1:-1}"
MAP=$OUT/fs/base/maps/falcon.map
run() { "$Q3MAP2" -game jk2 -fs_basepath "$OUT/fs" -fs_basepath "$GAME" "$@"; }
run -meta -metaadequatescore 0 -metagoodscore 0 -patchmeta -maxmapdrawsurfs 400000 "$MAP" > "$OUT/bsp.log" 2>&1 || { tail -30 "$OUT/bsp.log"; exit 1; }
if grep -q "leaked" "$OUT/bsp.log"; then echo "MAP LEAKED"; exit 1; fi
run -maxmapdrawsurfs 400000 -vis -fast "$MAP" > "$OUT/vis.log" 2>&1
run -threads 1 -maxmapdrawsurfs 400000 -light -fast -approx 0 -nocollapse "$MAP" > "$OUT/light.log" 2>&1 || { tail -30 "$OUT/light.log"; exit 1; }
PYTHONDONTWRITEBYTECODE=1 "${PYTHON:-/opt/homebrew/opt/python@3.11/bin/python3.11}" "$HERE/bake.py" "$OUT/fs/base/maps/falcon.bsp"   # the browser's lighting
rm -rf "$OUT/stage" && mkdir -p "$OUT/stage/maps" "$OUT/stage/shaders"
cp "$OUT/fs/base/maps/falcon.bsp" "$OUT/stage/maps/"
cp "$OUT/fs/base/shaders/falcon.shader" "$OUT/stage/shaders/"
rm -f "$OUT/zz_falcon.pk3"
(cd "$OUT/stage" && zip -q -r -X "$OUT/zz_falcon.pk3" .)
ls -la "$OUT/zz_falcon.pk3"
