#!/bin/sh
# Builds the Jedi Academy co-op from this repository (macOS):
#   scripts/coop/build-ja.sh            Mac app      -> install-ja/JediAcademy/openjk_sp.arm64.app (signed ad hoc)
#   scripts/coop/build-ja.sh win        Windows x64  -> install-win64-ja/JediAcademy (mingw-w64 cross build:
#                                       brew install mingw-w64) and the zip dist/JACoop-Win64.zip
#   scripts/coop/build-ja.sh all        both
# Needs cmake, ninja, and for the Mac app SDL2 (brew install cmake ninja sdl2). No game data is in the
# repository: every player copies the built files into their own Jedi Academy GameData folder (next to base/).
# JA_GAMEDATA=<your Jedi Academy GameData dir> also builds base/zz_coop.pk3 (the COOP button and menu) from your
# game's own menus; without it there is no button (co-op still starts from the console).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
WHAT=${1:-mac}
JA="-DBuildSPEngine=ON -DBuildSPGame=ON -DBuildSPRdVanilla=ON -DBuildSPRdVulkan=OFF
    -DBuildJK2SPEngine=OFF -DBuildJK2SPGame=OFF -DBuildJK2SPRdVanilla=OFF -DBuildJK2SPRdVulkan=OFF
    -DBuildMPEngine=OFF -DBuildMPRdVanilla=OFF -DBuildMPDed=OFF -DBuildMPGame=OFF -DBuildMPCGame=OFF
    -DBuildMPUI=OFF -DBuildMPRend2=OFF -DBuildTests=OFF -DBuildCoopTests=OFF"

pk3() {	# $1: folder that gets zz_coop.pk3
  if [ -n "${JA_GAMEDATA:-}" ] && [ -f "$ROOT/tools/ja/make_zz_coop.py" ]; then
    mkdir -p "$1/base" && python3 "$ROOT/tools/ja/make_zz_coop.py" "$JA_GAMEDATA/base" "$1/base/zz_coop.pk3"
  fi
}

if [ "$WHAT" = mac ] || [ "$WHAT" = all ]; then
  SDL=$(brew --prefix sdl2 2>/dev/null || true)
  cmake -S "$ROOT" -B "$ROOT/build-ja" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$ROOT/install-ja" ${SDL:+-DSDL2_DIR=$SDL/lib/cmake/SDL2} $JA
  cmake --build "$ROOT/build-ja"
  cmake --install "$ROOT/build-ja" || true	# prints a harmless install_name_tool "no LC_RPATH" error
  APP="$ROOT/install-ja/JediAcademy/openjk_sp.arm64.app"
  /usr/libexec/PlistBuddy -c 'Add :NSHighResolutionCapable bool true' "$APP/Contents/Info.plist" 2>/dev/null || true
  codesign --force --deep -s - "$APP"		# without it dyld kills the app (Code Signature Invalid)
  pk3 "$ROOT/install-ja/JediAcademy"
  echo "Mac: $APP"
fi

if [ "$WHAT" = win ] || [ "$WHAT" = all ]; then
  cmake -S "$ROOT" -B "$ROOT/build-win64-ja" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/Toolchains/x86_64-w64-mingw32-cross.cmake" -DUseInternalSDL2=ON \
    -DCMAKE_INSTALL_PREFIX="$ROOT/install-win64-ja" $JA
  cmake --build "$ROOT/build-win64-ja"
  cmake --install "$ROOT/build-win64-ja"
  OUT="$ROOT/dist/JACoop"
  rm -rf "$OUT" && mkdir -p "$OUT" && cp -R "$ROOT/install-win64-ja/JediAcademy/." "$OUT/"
  # mingw's thread runtime: the game links it dynamically (Homebrew keeps it in the toolchain folder)
  WP=$(find -L "$(brew --prefix mingw-w64 2>/dev/null || echo /usr)/" -name libwinpthread-1.dll -path '*x86_64*' 2>/dev/null | head -1)
  [ -n "$WP" ] && cp "$WP" "$OUT/" || echo "warning: libwinpthread-1.dll not found, copy it next to the exe"
  cp "$ROOT/scripts/coop/ja/"*.bat "$ROOT/scripts/coop/ja/README_COOP.txt" "$OUT/"
  pk3 "$OUT"
  (cd "$ROOT/dist" && rm -f JACoop-Win64.zip && zip -qr JACoop-Win64.zip JACoop)
  echo "Windows: $ROOT/dist/JACoop-Win64.zip"
fi
