#!/bin/sh
# Run as a regular user with sway installed, under a private headless compositor.
set -eu
cd "$(dirname "$0")/.."
pid=
runtime=$(mktemp -d)
cleanup() {
    if [ -n "$pid" ]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" || true
    fi
    rm -rf "$runtime"
}
trap cleanup EXIT
export XDG_RUNTIME_DIR="$runtime" WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
unset WAYLAND_DISPLAY DISPLAY SWAYSOCK TEST_PRIVATE_CLIPBOARD
for scale in 1.25 1.5; do
    cat > "$runtime/config" <<END
output * mode 1920x1080 scale $scale
xwayland disable
for_window [app_id=".*"] floating enable
default_border none
END
    sway -c "$runtime/config" >"$runtime/log" 2>&1 &
    pid=$!
    for i in $(seq 1 100); do
        [ -S "$runtime/wayland-1" ] && break
        sleep 0.05
    done
    if ! WAYLAND_DISPLAY=wayland-1 SDL_VIDEO_DRIVER=wayland EXPECT_SCALE="$scale" ./tests/sdl_test; then
        cat "$runtime/log"
        exit 1
    fi
    kill "$pid"
    wait "$pid" || true
    pid=
done
