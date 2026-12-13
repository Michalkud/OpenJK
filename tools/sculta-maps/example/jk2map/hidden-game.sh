#!/bin/sh
# Run the game with no window on a map and a console script, and keep its log and screenshots.
#   ./hidden-game.sh <pk3> <map> <script.cfg> <out dir> [vulkan|vanilla] [+set ...]
# In the script: "viewpos" logs "maps/<map>.bsp (x y z) : yaw", "screenshot" writes <out>/base/screenshots/,
# "setviewpos x y z yaw" moves the player, "com_maxfps 60" makes "wait N" N/60 s, end with "quit".
# The out dir is a throwaway home path: the game's own folders are only read.
set -e
PK3=$1; MAP=$2; CFG=$3; OUT=$4; R=${5:-vulkan}; shift 4; [ $# -gt 0 ] && shift
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
rm -rf "$OUT"; mkdir -p "$OUT/base"
cp "$PK3" "$CFG" "$OUT/base/"
ln -s "$ROOT/vk-run/home/base/textures" "$OUT/base/textures"          # the Vulkan build's normal maps
SDL_MAC_BACKGROUND_APP=1 SDL_VULKAN_LIBRARY=/opt/homebrew/lib/libMoltenVK.dylib \
  "$ROOT/vk-run/install/JediOutcast/openjo_sp-headless.app/Contents/MacOS/openjo_sp.arm64" \
  +set fs_basepath "$ROOT/xhn11-run" +set fs_homepath "$OUT" +set cl_renderer "rdjosp-$R" +set vid_hidden 1 \
  +set s_initsound 0 +set in_mouse 0 +set com_skipIntroVideo 1 +set r_fullscreen 0 +set r_mode 4 +set com_maxfps 60 \
  "$@" +devmap "$MAP" +exec "$(basename "$CFG")" > "$OUT/log" 2>&1 & P=$!
i=0; while kill -0 $P 2>/dev/null && [ $i -lt 300 ]; do perl -e 'select(undef,undef,undef,1)'; i=$((i+1)); done; kill $P 2>/dev/null || true
echo "$OUT/log"
