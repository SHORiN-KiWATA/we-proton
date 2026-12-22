#!/bin/bash
# wintun_threads.sh <runner dir> [32] [seconds per stress test]
# Run wintun_threads_probe in a user + network namespace of its own, with a
# throwaway prefix. Nothing on the real network is touched.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
runner=$(cd "$1" && pwd); shift
suffix=; [ "${1:-}" = 32 ] && { suffix=32; shift; }
seconds=${1:-5}
work=$(mktemp -d "${XDG_CACHE_HOME:-$HOME/.cache}/we-wintun.XXXXXX")
trap 'rm -rf "$work"' EXIT
cp "$here/wintun_threads_probe$suffix.exe" "$work/probe.exe"
export WINEPREFIX=$work/pfx WINEDEBUG=${WINEDEBUG:--all} WINEDLLOVERRIDES="wintun=b;mscoree,mshtml,winemenubuilder.exe=" RUNNER=$runner SECONDS_EACH=$seconds
unset DISPLAY WAYLAND_DISPLAY
cd "$work"
unshare -Urn bash -c '
    ip link set lo up
    echo 1 > /proc/sys/net/ipv6/conf/default/disable_ipv6
    "$RUNNER/files/bin/wine" wineboot -u > boot.log 2>&1
    timeout 75 "$RUNNER/files/bin/wine" probe.exe --isolated "$SECONDS_EACH" 2> err.log > out.txt &
    probe=$!
    while [ ! -e probe-ready ] && kill -0 $probe 2>/dev/null; do sleep 0.1; done
    ip addr add 10.9.9.1/24 dev thrprobe
    ip link set thrprobe up
    touch go
    (while kill -0 $probe 2>/dev/null; do [ -e delete-adapter ] && { ip link del thrprobe; break; }; sleep 0.1; done) &
    wait $probe; echo "exit $?" >> out.txt
    timeout 20 "$RUNNER/files/bin/wineserver" -k || true
'
tr -d '\r' < out.txt
[ ! -s err.log ] || { echo "--- stderr"; tail -n 5 err.log; }
