#!/bin/sh
# Use a private display and clipboard, never the running desktop.
set -eu
cd "$(dirname "$0")/.."
export XDG_RUNTIME_DIR="$(mktemp -d)"
pid=
cleanup() {
    if [ -n "$pid" ]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" || true
    fi
    rm -rf "$XDG_RUNTIME_DIR"
}
trap cleanup EXIT
unset WAYLAND_DISPLAY
export TEST_PRIVATE_CLIPBOARD=1
if [ "${1:-}" != --private ]; then
    xvfb-run -a -s "-screen 0 2600x1900x24 -nolisten tcp" "$PWD/tests/sdl-displays.sh" --private
    exit
fi
TEST_PRIVATE_X11=1 SDL_VIDEO_DRIVER=x11 ./tests/sdl_test
for scale in 1 2; do
    export WAYLAND_DISPLAY=wayland-test-$scale
    weston --backend=x11 --renderer=pixman --idle-time=0 --no-config \
        --width=1280 --height=900 --scale="$scale" --socket="$WAYLAND_DISPLAY" \
        >"$XDG_RUNTIME_DIR/weston.log" 2>&1 &
    pid=$!
    for i in $(seq 1 100); do
        if [ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]; then break; fi
        sleep 0.05
    done
    if ! EXPECT_SCALE="$scale" SDL_VIDEO_DRIVER=wayland ./tests/sdl_test; then
        cat "$XDG_RUNTIME_DIR/weston.log"
        exit 1
    fi
    kill "$pid"
    wait "$pid" || true
    pid=
done
