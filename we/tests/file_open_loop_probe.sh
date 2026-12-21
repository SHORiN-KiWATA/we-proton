#!/bin/bash
# How much wineserver's memory grows when a program opens a file many times.
#
#   we/tests/file_open_loop_probe.sh <runner dir> [output file]
#
# Runs file_open_loop_probe.exe in the Steam Linux Runtime 4.0 with a new prefix
# and a private Xvfb, first with 1000 opens, then twice with 200000 in the same
# session, and prints wineserver's resident memory after each.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
[ $# -ge 1 ] || { sed -n '2,8p' "$0"; exit 2; }
RUNNER=$(cd "$1" && pwd)
OUT=${2:-/dev/stdout}
ENTRY=$HOME/.local/share/umu/steamrt4/_v2-entry-point
[ -f "$HERE/file_open_loop_probe.exe" ] || { echo "run we/tests/build.sh first" >&2; exit 1; }
WORK=$(mktemp -d "${XDG_CACHE_HOME:-$HOME/.cache}/we-openloop.XXXXXX")
mkdir -p "$WORK/prefix" "$WORK/steam"
DPY=150
while [ -e /tmp/.X11-unix/X$DPY ]; do DPY=$((DPY + 1)); done
Xvfb :$DPY -screen 0 1280x800x24 -nolisten tcp > /dev/null 2>&1 &
XVFB=$!
trap 'kill $XVFB 2> /dev/null || true; rm -rf "$WORK"' EXIT
sleep 1
run() {
    env -u WAYLAND_DISPLAY STEAM_COMPAT_DATA_PATH="$WORK/prefix" STEAM_COMPAT_CLIENT_INSTALL_PATH="$WORK/steam" \
    SteamAppId=0 SteamGameId=0 UMU_ID=wegame-launcher UMU_USE_STEAM=0 PROTON_USE_WOW64=1 \
    DISPLAY=:$DPY timeout 120 "$ENTRY" --verb=waitforexitandrun -- \
        "$RUNNER/proton" waitforexitandrun 'C:\windows\system32\cmd.exe' /c "$1" >> "$WORK/log" 2>&1
}
# the wineserver of this prefix, by its environment
server_rss() {
    local p
    for p in $(pgrep -x wineserver); do
        if tr '\0' '\n' < "/proc/$p/environ" 2> /dev/null | grep -qF "WINEPREFIX=$WORK/prefix/pfx"; then
            awk '/^VmRSS/ {print $2}' "/proc/$p/status"
            return
        fi
    done
}
run "exit 0"
T=$WORK/prefix/pfx/drive_c/we-tests
mkdir -p "$T"
cp "$HERE/file_open_loop_probe.exe" "$T/"
P='file_open_loop_probe.exe'
run "cd /d C:\\we-tests && $P 1000 3000 > 1.txt & $P 200000 3000 > 2.txt & $P 200000 3000 > 3.txt" &
RUN=$!
{
    for n in 1 2 3; do
        for _ in $(seq 600); do
            grep -q . "$T/$n.txt" 2> /dev/null && break
            kill -0 $RUN 2> /dev/null || break
            sleep 0.1
        done
        sleep 0.5
        echo "$(tr -d '\r' < "$T/$n.txt"): wineserver $(server_rss) KiB"
    done
} > "$OUT"
wait $RUN
