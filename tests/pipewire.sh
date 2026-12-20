#!/bin/sh
# A private server, session manager, config and null sink. No hardware.
set -eu
cd "$(dirname "$0")/.."
if [ "${1:-}" != --session ]; then
    exec dbus-run-session -- ./tests/pipewire.sh --session
fi
runtime=$(mktemp -d)
export XDG_RUNTIME_DIR="$runtime" PIPEWIRE_RUNTIME_DIR="$runtime"
export HOME="$runtime" XDG_CONFIG_HOME="$runtime/config" XDG_STATE_HOME="$runtime/state"
export XDG_CACHE_HOME="$runtime/cache" PIPEWIRE_REMOTE=pipewire-0
unset PIPEWIRE_CONFIG_NAME PIPEWIRE_NODE PIPEWIRE_PROPS
pw= wp= rec= client=
cleanup() {
    for pid in $client $rec $wp $pw; do
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
    rm -rf "$runtime"
}
trap cleanup EXIT
mkdir -p "$XDG_CONFIG_HOME/pipewire/pipewire.conf.d"
cp "${PIPEWIRE_CONFIG_DIR:-/usr/share/pipewire}/pipewire.conf" "${PIPEWIRE_CONFIG_DIR:-/usr/share/pipewire}/client.conf" "$XDG_CONFIG_HOME/pipewire/"
export PIPEWIRE_CONFIG_DIR="$XDG_CONFIG_HOME/pipewire"
cat > "$XDG_CONFIG_HOME/pipewire/pipewire.conf.d/99-rdesktop.conf" <<'CONF'
context.objects = [
 { factory = adapter args = {
    factory.name = support.null-audio-sink
    node.name = rdp-test-sink
    media.class = Audio/Sink
    audio.position = [ FL FR ]
 } }
]
CONF
./tests/pipewire missing
pipewire >"$runtime/daemon.log" 2>&1 &
pw=$!
for i in $(seq 1 100); do
    if [ -S "$runtime/pipewire-0" ]; then break; fi
    sleep .02
done
wireplumber -p policy >"$runtime/wp.log" 2>&1 &
wp=$!
for i in $(seq 1 50); do
    if pw-link -i | grep -q '^rdp-test-sink:playback_FL'; then break; fi
    sleep .05
done
if ! pw-link -i | grep -q '^rdp-test-sink:playback_FL'; then
    cat "$runtime/daemon.log" "$runtime/wp.log"
    exit 1
fi
pw-record --target rdp-test-sink -P '{ stream.capture.sink = true }' \
    --rate 48000 --channels 2 --format s16 --raw - >"$runtime/audio" &
rec=$!
sleep .25
./tests/pipewire auto
sleep .2
kill -INT "$rec"
wait "$rec" || true
rec=
python3 - "$runtime/audio" <<'PY'
from array import array
import sys
with open(sys.argv[1], 'rb') as f:
    data = array('h', f.read())
if sys.byteorder == 'big':
    data.byteswap()
left, right = data[0::2], data[1::2]
start = next(i for i, v in enumerate(left) if abs(v) > 4000)
def tone(samples, offset, expected):
    window = samples[start + offset : start + offset + 9600]
    assert len(window) == 9600
    crossings = sum(a <= 0 < b for a,b in zip(window, window[1:]))
    assert abs(crossings * 5 - expected) <= 10, (offset, crossings, expected)
    if not expected:
        assert max(map(abs, window)) < 100
# First 400 ms stereo, next 400 ms with right muted.
tone(left, 4800, 1000)
tone(right, 4800, 2000)
tone(left, 24000, 1000)
tone(right, 24000, 0)
# Mono resampled from 8 kHz, then stereo again. Allow stream setup gaps.
for samples in left, right:
    tone(samples, 48000, 1000)
tone(left, 90000, 1000)
tone(right, 90000, 2000)
print("PipeWire sink monitor, stereo balance and resampling PASS")
PY
./tests/pipewire play

./tests/pipewire loss > "$runtime/loss" &
client=$!
for i in $(seq 1 200); do
    if grep -q '^ready' "$runtime/loss" 2>/dev/null; then break; fi
    sleep .01
done
grep -q '^ready' "$runtime/loss"
kill "$pw"
wait "$pw" || true
pw=
wait "$client"
client=
grep 'daemon loss PASS' "$runtime/loss"
