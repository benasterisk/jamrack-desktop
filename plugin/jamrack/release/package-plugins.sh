#!/usr/bin/env bash
# Packages of the published VST3 plugins, from a build made with -DJAMRACK_FLUIDSYNTH_SHARED=ON
# (PUBLISHING.md). Works in Git Bash, on Linux and on macOS.
#   package-plugins.sh <build folder> <GeneralUser-GS.sf2> <output folder> <windows-x64|macos-universal|linux-x86_64>
set -euo pipefail
BUILD=$1 SF2=$2 OUT=$3 SYSTEM=$4
HERE=$(cd "$(dirname "$0")" && pwd)
MIDPLUCK=0.3.0 JAMRACK=0.4.0
mkdir -p "$OUT"
STAGE=$(mktemp -d "$OUT/stage.XXXXXX")
trap 'rm -rf "$STAGE"' EXIT
bundle() { # target, product
  local b
  for b in "$BUILD/$1_artefacts/Release/VST3/$2.vst3" "$BUILD/$1_artefacts/VST3/$2.vst3"; do [ -d "$b" ] && { echo "$b"; return; }; done
  echo "no $2.vst3 in $BUILD" >&2; exit 1
}
finish() { # folder name, notices, readme, "licences to leave out"
  local dir="$STAGE/$1" l
  cp "$HERE/LICENSE.txt" "$dir/LICENSE.txt"; cp "$HERE/plugins/$2" "$dir/THIRD-PARTY-NOTICES.txt"; cp "$HERE/plugins/$3" "$dir/README.txt"
  cp -R "$HERE/licences" "$dir/licences"
  for l in $4; do rm "$dir/licences/$l"; done
  # the notices also travel inside each bundle, which is what people copy
  local b
  for b in "$dir"/*.vst3; do
    cp "$dir/LICENSE.txt" "$dir/THIRD-PARTY-NOTICES.txt" "$b/Contents/Resources/"
    cp -R "$dir/licences" "$b/Contents/Resources/licences"
    rm -f "$b"/Contents/Resources/OFL-*.txt   # they are in licences/
    if [ "$SYSTEM" = macos-universal ]; then
      # every program and library of the bundle must hold both processors
      find "$b/Contents" -type f \( -path '*/MacOS/*' -o -name '*.dylib' \) | while read -r f; do lipo "$f" -verify_arch x86_64 arm64 || { echo "not universal: $f" >&2; exit 1; }; done
      xattr -cr "$b"; codesign --force --deep -s - "$b"; codesign --verify --deep --strict "$b"
    fi
    if [ "$SYSTEM" = linux-x86_64 ]; then find "$b" -name '*.so*' -exec strip --strip-unneeded {} +; fi
  done
  find "$dir" -name '*.lib' -o -name '*.exp' -o -name '*.pdb' | while read -r f; do rm "$f"; done
  case $SYSTEM in
    linux-x86_64) tar -C "$STAGE" --owner=0 --group=0 -czf "$OUT/$1.tar.gz" "$1" ;;
    macos-universal) rm -f "$OUT/$1.zip"; (cd "$STAGE" && ditto -c -k --norsrc --keepParent "$1" "$OUT/$1.zip") ;;
    *)            rm -f "$OUT/$1.zip"; (cd "$STAGE" && powershell.exe -NoProfile -Command "Add-Type -A System.IO.Compression.FileSystem; \$z=[IO.Compression.ZipFile]::Open('$(cygpath -w "$OUT/$1.zip")','Create'); Get-ChildItem -Recurse -File '$1' | % { [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(\$z,\$_.FullName,(Resolve-Path -Relative \$_.FullName).Substring(2).Replace('\\','/'),'Optimal') }; \$z.Dispose()") ;;
  esac
}
OUT=$(cd "$OUT" && pwd)
M="MidPluck-$MIDPLUCK-$SYSTEM"; J="JamRack-plugins-$JAMRACK-$SYSTEM"
mkdir "$STAGE/$M" "$STAGE/$J"
cp -R "$(bundle midpluck MidPluck)" "$STAGE/$M/"
for p in "jamrack_fx|JamRack FX" "jamrack_inst|JamRack Inst"; do
  cp -R "$(bundle "${p%|*}" "${p#*|}")" "$STAGE/$J/"
  mkdir -p "$STAGE/$J/${p#*|}.vst3/Contents/Resources/soundfonts"
  cp "$SF2" "$STAGE/$J/${p#*|}.vst3/Contents/Resources/soundfonts/GeneralUser-GS.sf2"
done
finish "$M" THIRD-PARTY-NOTICES-MidPluck.txt README-MidPluck.txt "GeneralUser-GS.txt LGPL-2.1-FluidSynth.txt MuseScore_General.md"
finish "$J" THIRD-PARTY-NOTICES-JamRack.txt README-JamRack.txt ""
ls -l "$OUT"
