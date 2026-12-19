#!/bin/bash
# Run a command inside a private virtual KWin, never on the user's desktop.
# Usage: KWIN_SOCKET=pusu-NAME checks/private_kwin.sh PIXEL_W PIXEL_H SCALE command...
# The output is PIXEL_W x PIXEL_H pixels at the given desktop scale (set with kscreen-doctor inside this
# KWin only: in-process backend, no D-Bus) and the scale is proven (logical width = pixels / scale).
# HOME and XDG_* point at a private directory (KWIN_HOME, default /tmp/$KWIN_SOCKET). The command runs
# with WAYLAND_DISPLAY set; on exit, signal or timeout the command's whole process tree and the KWin die.
set -u
SOCK=${KWIN_SOCKET:?set KWIN_SOCKET to a unique socket name}
KW_W=$1 KW_H=$2 KW_S=$3; shift 3
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
H=${KWIN_HOME:-/tmp/$SOCK}
export HOME="$H" XDG_CONFIG_HOME="$H/config" XDG_DATA_HOME="$H/data" XDG_CACHE_HOME="$H/cache"
mkdir -p "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_CACHE_HOME"
rm -f "$XDG_CONFIG_HOME/kwinoutputconfig.json"
unset DISPLAY
kwin_wayland --virtual --socket "$SOCK" --width "$KW_W" --height "$KW_H" --no-lockscreen \
  --exit-with-session -- sleep infinity >"$H/kwin.log" 2>&1 &
KW=$!
killtree() { local c; for c in $(pgrep -P "$1"); do killtree "$c"; done; kill -9 "$1" 2>/dev/null; }
cleanup() {
  local c; for c in $(pgrep -P $$); do [ "$c" != "$KW" ] && killtree "$c"; done
  kill $KW 2>/dev/null; sleep 1; kill -9 $KW 2>/dev/null; pkill -f "kwin_wayland --virtual --socket $SOCK " 2>/dev/null
}
trap cleanup EXIT INT TERM HUP
for _ in $(seq 1 40); do [ -S "$XDG_RUNTIME_DIR/$SOCK" ] && break; sleep 0.25; done
sleep 1
export WAYLAND_DISPLAY=$SOCK SDL_VIDEODRIVER=wayland SDL_AUDIODRIVER=dummy
want=$(python3 -c "print(round($KW_W/$KW_S))")
got=
for _ in 1 2 3 4 5 6; do
  got=$(wayland-info 2>/dev/null | grep -oE 'logical_width: [0-9]+' | grep -oE '[0-9]+' | head -1)
  [ "$got" = "$want" ] && break
  env -u DBUS_SESSION_BUS_ADDRESS KSCREEN_BACKEND_INPROCESS=1 KSCREEN_BACKEND=KWayland \
    timeout 20 kscreen-doctor "output.Virtual-0.scale.$KW_S" >/dev/null 2>&1
  sleep 1
done
echo "private KWin $SOCK: ${KW_W}x${KW_H} pixels, logical width $got (want $want), scale $KW_S"
[ "$got" = "$want" ] || { echo "output scale not applied" >&2; exit 3; }
"$@" &
wait $!
