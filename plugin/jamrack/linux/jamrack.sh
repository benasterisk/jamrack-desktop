#!/usr/bin/env bash
# JamRack (Linux): starts the app of this folder (~/JamRack-app/jamrack.sh, copied there by
# install-app.sh). The app is an X11 program: under a Wayland desktop (KDE Plasma, GNOME) it
# runs through XWayland, which every such desktop provides.
HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
APP="$HERE/JamRack"
if [ ! -x "$APP" ]; then
  echo "JamRack is not in $HERE (run plugin/jamrack/linux/install-app.sh)" >&2
  exit 1
fi
# JamRack talks to JACK through the libjack it finds. Ubuntu Studio points the system's libjack
# to PipeWire's (pipewire-jack); elsewhere pw-jack does it for this program only.
if command -v pw-jack >/dev/null 2>&1 && ! ldconfig -p 2>/dev/null | grep -q 'pipewire-0.3/jack/libjack.so.0'; then
  exec pw-jack "$APP" "$@"
fi
exec "$APP" "$@"
