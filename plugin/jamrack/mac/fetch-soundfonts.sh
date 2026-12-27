#!/usr/bin/env bash
# macOS: downloads the two SoundFonts of JamRack's GM engine from their official sources into
# ~/JamRack-app/soundfonts (or DIR) and checks their SHA-256 (the same files and hashes as the
# Windows and Linux versions: plugin/jamrack/README.md, "SoundFonts"). Already there and right: kept.
#
#   bash plugin/jamrack/mac/fetch-soundfonts.sh [DIR]
set -euo pipefail
DIR="${1:-$HOME/JamRack-app/soundfonts}"
mkdir -p "$DIR"
right() {   # file sha256
  [ "$(shasum -a 256 "$1" | awk '{print $1}')" = "$2" ]
}
fetch() {   # file url sha256
  local f="$DIR/$1"
  if [ -f "$f" ] && right "$f" "$3"; then
    echo "$1: already there, SHA-256 right"
    return
  fi
  echo "$1: downloading from $2"
  curl -fL --retry 3 -o "$f.part" "$2"
  if right "$f.part" "$3"; then
    mv "$f.part" "$f"
    echo "$1: SHA-256 right"
  else
    rm -f "$f.part"
    echo "$1: WRONG SHA-256, file removed" >&2
    exit 1
  fi
}
fetch GeneralUser-GS.sf2 \
  "https://raw.githubusercontent.com/mrbumpy409/GeneralUser-GS/97049183643d5fc5a9322a69c5b09efb667c6c3a/GeneralUser-GS.sf2" \
  9575028c7a1f589f5770fccc8cff2734566af40cd26ed836944e9a5152688cfe
fetch MuseScore_General.sf2 \
  "https://ftp.osuosl.org/pub/musescore/soundfont/MuseScore_General/MuseScore_General.sf2" \
  ee51d2c4b1525e70f19a45909c4fd7a2e26d91d115fa89dbf5a6bc413d8b9bf3
