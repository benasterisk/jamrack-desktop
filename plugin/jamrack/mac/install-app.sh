#!/usr/bin/env bash
# macOS: builds (unless --no-build) and installs the JamRack app into a self-contained folder,
# ~/JamRack-app by default (plugin/jamrack/README-mac.md):
#   JamRack.app        the program (built from plugin/, target jamrack_app, Release)
#   licences/          the font licences (SIL OFL 1.1) and the program's notice
#   soundfonts/        GeneralUser-GS.sf2 and MuseScore_General.sf2 (fetch-soundfonts.sh)
# plus a shortcut on the desktop. No sudo, nothing outside the user's home.
#
#   bash plugin/jamrack/mac/install-app.sh [--no-build] [--dest DIR]
set -euo pipefail
REPO="$(cd "$(dirname "$0")/../../.." && pwd)"
DEST="$HOME/JamRack-app"
BUILD=1
while [ $# -gt 0 ]; do
  case "$1" in
    --no-build) BUILD=0 ;;
    --dest) DEST="$2"; shift ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
B="$REPO/plugin/build-mac"
# what the port keeps in ~/jamrack-deps (docs/mac-port-status.md): CMake itself, and local copies of
# the JUCE and FluidSynth sources (used when they are there; else CMake downloads them)
DEPS="$HOME/jamrack-deps"
[ -d "$DEPS/cmake-bin" ] && PATH="$DEPS/cmake-bin:$PATH"
command -v cmake >/dev/null 2>&1 || { echo "CMake not found (expected in $DEPS/cmake-bin or on the PATH)" >&2; exit 1; }
if [ "$BUILD" = 1 ]; then
  if [ ! -f "$B/CMakeCache.txt" ]; then
    GEN="Unix Makefiles"
    command -v ninja >/dev/null 2>&1 && GEN="Ninja"
    EXTRA=()
    [ -f "$DEPS/JUCE/CMakeLists.txt" ] && EXTRA+=("-DFETCHCONTENT_SOURCE_DIR_JUCE=$DEPS/JUCE")
    [ -f "$DEPS/fluidsynth/fluidsynth-2.5.7.tar.gz" ] && EXTRA+=("-DJAMRACK_FLUIDSYNTH_ARCHIVE=$DEPS/fluidsynth/fluidsynth-2.5.7.tar.gz")
    cmake -S "$REPO/plugin" -B "$B" -G "$GEN" -DCMAKE_BUILD_TYPE=Release \
      -DJAMRACK_COPY_AFTER_BUILD=OFF -DJAMRACK_APP_COPY_AFTER_BUILD=OFF ${EXTRA[@]+"${EXTRA[@]}"}
  fi
  cmake --build "$B" --target jamrack_app_Standalone -j "$(sysctl -n hw.ncpu)"
fi
APP="$B/jamrack_app_artefacts/Release/Standalone/JamRack.app"
BIN="$APP/Contents/MacOS/JamRack"
[ -x "$BIN" ] || { echo "no program at $BIN: build first" >&2; exit 1; }
# refuse a program older than its shared code (a build stopped on another target)
LIB="$B/jamrack_app_artefacts/Release/libJamRack_SharedCode.a"
if [ -f "$LIB" ] && [ "$LIB" -nt "$BIN" ]; then
  echo "the program $BIN is older than its shared code $LIB: build the target jamrack_app_Standalone first" >&2
  exit 1
fi

# never under a running JamRack (7 December 2026: the bundle was replaced while the owner used it)
if pgrep -x JamRack >/dev/null 2>&1 && [ -d "$DEST/JamRack.app" ]; then
  echo "JamRack is running: quit it (Cmd + Q), then run this script again (--no-build installs what is built)" >&2
  exit 1
fi
mkdir -p "$DEST/licences" "$DEST/soundfonts"
rm -rf "$DEST/JamRack.app"
ditto "$APP" "$DEST/JamRack.app"
# a local (ad hoc) signature: macOS then remembers the microphone permission for this build
codesign --force --deep --sign - "$DEST/JamRack.app" >/dev/null 2>&1 || echo "  note: codesign failed, the app is left unsigned"
install -m 644 "$REPO/plugin/resources/fonts/unbounded/OFL.txt" "$DEST/licences/OFL-Unbounded.txt"
install -m 644 "$REPO/plugin/resources/fonts/barlowcondensed/OFL.txt" "$DEST/licences/OFL-BarlowCondensed.txt"
install -m 644 "$REPO/plugin/resources/fonts/splinesansmono/OFL.txt" "$DEST/licences/OFL-SplineSansMono.txt"
install -m 644 "$REPO/plugin/LICENSE" "$DEST/licences/JamRack-LICENSE.txt"

# the shortcut on the desktop
if [ -d "$HOME/Desktop" ]; then
  ln -sfn "$DEST/JamRack.app" "$HOME/Desktop/JamRack.app"
fi

echo "JamRack installed in $DEST"
for f in GeneralUser-GS.sf2 MuseScore_General.sf2; do
  [ -f "$DEST/soundfonts/$f" ] || echo "  missing SoundFont $f: run plugin/jamrack/mac/fetch-soundfonts.sh"
done
