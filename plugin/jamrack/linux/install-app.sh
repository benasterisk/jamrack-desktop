#!/usr/bin/env bash
# Builds (unless --no-build) and installs the JamRack app into a self-contained folder,
# ~/JamRack-app by default (plugin/jamrack/README-linux.md):
#   JamRack            the program (built from plugin/, target jamrack_app, Release)
#   jamrack.sh         the launcher
#   jamrack-icon.png   the icon
#   licences/          the font licences (SIL OFL 1.1) and the program's notice
#   soundfonts/        GeneralUser-GS.sf2 and MuseScore_General.sf2 (fetch-soundfonts.sh)
# plus the menu entry ~/.local/share/applications/jamrack.desktop and, when the folder
# exists, a shortcut on the desktop. No sudo, nothing outside the user's home.
#
#   bash plugin/jamrack/linux/install-app.sh [--no-build] [--dest DIR]
set -euo pipefail
REPO="$(cd "$(dirname "$(readlink -f "$0")")/../../.." && pwd)"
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
B="$REPO/plugin/build-linux"
if [ "$BUILD" = 1 ]; then
  if [ ! -f "$B/build.ninja" ]; then
    cmake -S "$REPO/plugin" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DJAMRACK_COPY_AFTER_BUILD=OFF -DJAMRACK_APP_COPY_AFTER_BUILD=OFF
  fi
  cmake --build "$B" --target jamrack_app_Standalone -j "$(nproc)"
fi
BIN="$B/jamrack_app_artefacts/Release/Standalone/JamRack"
[ -x "$BIN" ] || { echo "no program at $BIN: build first" >&2; exit 1; }
# A build that stops on another target (the Linux VST3 targets do not link) can leave the program
# unlinked while its shared code is fresh: refuse to install a program older than that code (this
# installed a stale program on 30 October 2026).
LIB="$B/jamrack_app_artefacts/Release/libJamRack_SharedCode.a"
if [ -f "$LIB" ] && [ "$LIB" -nt "$BIN" ]; then
  echo "the program $BIN is older than its shared code $LIB: build the target jamrack_app_Standalone first" >&2
  exit 1
fi

mkdir -p "$DEST/licences" "$DEST/soundfonts"
install -m 755 "$BIN" "$DEST/JamRack"
install -m 755 "$REPO/plugin/jamrack/linux/jamrack.sh" "$DEST/jamrack.sh"
install -m 644 "$REPO/plugin/jamrack/resources/jamrack-icon.png" "$DEST/jamrack-icon.png"
install -m 644 "$REPO/plugin/resources/fonts/unbounded/OFL.txt" "$DEST/licences/OFL-Unbounded.txt"
install -m 644 "$REPO/plugin/resources/fonts/barlowcondensed/OFL.txt" "$DEST/licences/OFL-BarlowCondensed.txt"
install -m 644 "$REPO/plugin/resources/fonts/splinesansmono/OFL.txt" "$DEST/licences/OFL-SplineSansMono.txt"
install -m 644 "$REPO/plugin/LICENSE" "$DEST/licences/JamRack-LICENSE.txt"

# the menu entry (and the desktop shortcut)
APPS="$HOME/.local/share/applications"
mkdir -p "$APPS"
cat > "$APPS/jamrack.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=JamRack
GenericName=Guitar rack and looper
Comment=Plays the JamRack rack from the guitar, with a looper
Exec="$DEST/jamrack.sh"
Path=$DEST
Icon=$DEST/jamrack-icon.png
Terminal=false
Categories=AudioVideo;Audio;Music;
StartupWMClass=JamRack
EOF
chmod 644 "$APPS/jamrack.desktop"
DESKTOP_DIR="$(xdg-user-dir DESKTOP 2>/dev/null || echo "$HOME/Desktop")"
if [ -d "$DESKTOP_DIR" ] && [ "$DESKTOP_DIR" != "$HOME" ]; then
  install -m 755 "$APPS/jamrack.desktop" "$DESKTOP_DIR/jamrack.desktop"
  # KDE / GNOME: a launcher marked trusted opens without asking
  gio set "$DESKTOP_DIR/jamrack.desktop" metadata::trusted true 2>/dev/null || true
fi
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$APPS" >/dev/null 2>&1 || true

echo "JamRack installed in $DEST"
for f in GeneralUser-GS.sf2 MuseScore_General.sf2; do
  [ -f "$DEST/soundfonts/$f" ] || echo "  missing SoundFont $f: run plugin/jamrack/linux/fetch-soundfonts.sh"
done
