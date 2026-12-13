#!/bin/sh
# Play the Falcon map. It has its own settings and saves in ./home, so the game folders are not touched.
#   ./play-falcon.sh            normal renderer, window
#   ./play-falcon.sh vulkan     the Vulkan renderer (vk-run build) with its effects
#   FULL=1 ./play-falcon.sh ... fullscreen
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
HOME_DIR="$HERE/home"
mkdir -p "$HOME_DIR/base"
cp "$HERE/build/zz_falcon.pk3" "$HOME_DIR/base/"
if [ "${FULL:-0}" != 0 ]; then VID="+set r_fullscreen 1 +set r_mode -2"; else VID="+set r_fullscreen 0 +set r_mode -1 +set r_customwidth 1600 +set r_customheight 900"; fi
if [ "$1" = vulkan ]; then
  # the Vulkan build's normal maps, read from where they are
  ln -sfn "$ROOT/vk-run/home/base/textures" "$HOME_DIR/base/textures"
  APP="$ROOT/vk-run/install/JediOutcast/openjo_sp.arm64.app"
  RTLIB="$ROOT/vk-run/moltenvk-rt/libMoltenVK.dylib"
  if [ "${RT:-1}" != 0 ] && [ -f "$RTLIB" ]; then
    ENV="--env SDL_VULKAN_LIBRARY=$RTLIB --env MVK_CONFIG_ENABLE_EXPERIMENTAL_RAY_TRACING=1"
  else
    ENV="--env SDL_VULKAN_LIBRARY=/opt/homebrew/lib/libMoltenVK.dylib"
  fi
  LOG="$HERE/play-vulkan.log"; : > "$LOG"
  open -n -a "$APP" $ENV --stdout "$LOG" --stderr "$LOG" --args \
    +set fs_basepath "$ROOT/xhn11-run" +set fs_homepath "$HOME_DIR" +set cl_renderer rdjosp-vulkan \
    +set com_skipIntroVideo 1 $VID +set r_fbo 1 +set r_ext_multisample 0 +set r_ssr 0 \
    +set r_emissive 1 +set r_DynamicGlow 1 +set r_ddgi 0 +set r_normalMaps 3 \
    +set r_normalMapsDirect 2 +devmap falcon
else
  exec "$ROOT/xhn11-OpenJK/install/JediOutcast/openjo_sp.arm64.app/Contents/MacOS/openjo_sp.arm64" \
    +set fs_basepath "$ROOT/xhn11-run" +set fs_homepath "$HOME_DIR" +set com_skipIntroVideo 1 $VID +devmap falcon
fi
