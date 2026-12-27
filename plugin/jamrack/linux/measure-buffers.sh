#!/usr/bin/env bash
# Measures, on the real sound card, the smallest JACK buffer JamRack's engine holds without a
# dropout (xrun), with three loads, and prints a table (plugin/jamrack/README-linux.md,
# "Mesures"). The output to the card is SILENT (the work is the same): nothing is heard.
#   load "normal"  the default rack (GM piano, GeneralUser GS), guitar MONO
#   load "poly"    the default rack, guitar POLY
#   load "heavy"   4 modules (ANALOG Supersaw, GM piano, SFZ basses, GM drums), guitar POLY and
#                  16-note chords every 2 s (the Windows benchmark)
# JamRack itself must be closed (one program per card is simplest). The JACK buffer found at
# the start is given back at the end.
#
#   bash plugin/jamrack/linux/measure-buffers.sh [--device GCS-5] [--seconds 60] [--buffers "64 128 256"] [--take file.wav]
set -uo pipefail
export LC_NUMERIC=C      # the reports use a decimal point (a French locale's printf wants a comma)
REPO="$(cd "$(dirname "$(readlink -f "$0")")/../../.." && pwd)"
TOOL="$REPO/plugin/build-linux/jamrack_app_check_artefacts/Release/jamrack_app_check"
DEVICE=""
SECONDS_EACH=60
BUFFERS="64 128 256"
TAKE="$HOME/guitarset/audio_mono-pickup_mix/00_BN2-166-Ab_comp_mix.wav"
while [ $# -gt 0 ]; do
  case "$1" in
    --device) DEVICE="$2"; shift ;;
    --seconds) SECONDS_EACH="$2"; shift ;;
    --buffers) BUFFERS="$2"; shift ;;
    --take) TAKE="$2"; shift ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
[ -x "$TOOL" ] || { echo "build jamrack_app_check first (README-linux.md)" >&2; exit 1; }
[ -f "$TAKE" ] || { echo "no guitar take at $TAKE (--take file.wav)" >&2; exit 1; }
OUT="${XDG_CACHE_HOME:-$HOME/.cache}/jamrack-measures/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT"
echo "CPU governor: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null), frequency now $(( $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null || echo 0) / 1000 )) MHz"
echo "reports in $OUT"
printf '%-7s %-7s %6s %6s %8s %8s %6s\n' load buffer xruns late "p99 ms" "max ms" "CPU %"
for load in normal poly heavy; do
  case "$load" in
    normal) ARGS=(--mode mono --rack gm:0 --notes 0) ;;
    poly)   ARGS=(--mode poly --rack gm:0 --notes 0) ;;
    heavy)  ARGS=(--mode poly --notes 16) ;;
  esac
  for b in $BUFFERS; do
    J="$OUT/$load-$b.json"
    "$TOOL" live --type JACK ${DEVICE:+--device "$DEVICE"} --buffer "$b" --seconds "$SECONDS_EACH" \
      --wav "$TAKE" "${ARGS[@]}" --out "$J" > "$OUT/$load-$b.log" 2>&1
    v() { grep -o "\"$1\": [-0-9.]*" "$J" 2>/dev/null | head -1 | awk '{print $2}'; }
    printf '%-7s %-7s %6s %6s %8.2f %8.2f %6.1f\n' "$load" "$b" "$(v xruns)" "$(v lateCallbacks)" \
      "$(v processBlockP99Ms)" "$(v processBlockMaxMs)" "$(v cpuMeanPercent)"
  done
done
echo "The smallest buffer with 0 xruns for the load you play is the one to choose in JamRack"
echo "(Audio / MIDI settings, JACK buffer). For the final word, run it for 600 seconds: --seconds 600."
