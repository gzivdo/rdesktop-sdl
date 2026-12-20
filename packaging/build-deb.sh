#!/usr/bin/env bash
# Build from tracked working-tree files without reusing local objects.
set -euo pipefail
cd "$(dirname "$0")/.."
out=$PWD/dist
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
. /etc/os-release
arch=$(dpkg --print-architecture)
version="1.9.0+sdl${GITHUB_RUN_NUMBER:-0}.ubuntu$VERSION_ID"
jobs=${JOBS:-$(nproc)}
mkdir -p "$out" "$work/src"
git ls-files -z | tar --null -T - -cf - | tar -xf - -C "$work/src"
cd "$work/src"

# Noble has no system SDL3. Keep the static build private to this package.
extra=
if [[ "$VERSION_ID" == 24.04 ]]; then
    sdl=3.4.22
    curl -fsSL --retry 3 "https://github.com/libsdl-org/SDL/releases/download/release-$sdl/SDL3-$sdl.tar.gz" -o "$work/sdl.tar.gz"
    echo "60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427  $work/sdl.tar.gz" | sha256sum -c -
    tar -xzf "$work/sdl.tar.gz" -C "$work"
    cmake -S "$work/SDL3-$sdl" -B "$work/build" -G Ninja \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$work/sdl" -DCMAKE_INSTALL_LIBDIR=lib \
        -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF \
        -DSDL_X11=ON -DSDL_WAYLAND=ON
    cmake --build "$work/build" --parallel "$jobs"
    cmake --install "$work/build"
    export PKG_CONFIG_PATH="$work/sdl/lib/pkgconfig"
    SDL_LIBS=$(pkg-config --static --libs sdl3)
    export SDL_LIBS
    # SDL loads its display backends with dlopen.
    extra=", libx11-6, libxext6, libxrandr2, libxcursor1, libxi6, libxfixes3, libxss1, libwayland-client0, libwayland-cursor0, libwayland-egl1, libxkbcommon0, libdecor-0-0, libegl1, libgl1"
fi

./bootstrap
OSTYPE=linux-gnu ./configure --prefix=/usr --disable-smartcard --with-sound=pipewire
maps=/usr/share/rdesktop-sdl/keymaps/
make -j"$jobs" KEYMAP_PATH="$maps" rdesktop-sdl check-sdl check-latency
pkg=$PWD/debian/rdesktop-sdl
bin=$pkg/usr/bin/rdesktop-sdl
doc=$pkg/usr/share/doc/rdesktop-sdl
install -Dm755 rdesktop-sdl "$bin"
make installkeymaps DESTDIR="$pkg" KEYMAP_PATH="$maps"
install -Dm644 doc/SDL3.md "$doc/SDL3.md"
install -Dm644 COPYING "$doc/copyright"
if [[ -n "$extra" ]]; then
    install -m644 "$work/SDL3-$sdl/LICENSE.txt" "$doc/SDL-LICENSE.txt"
fi
mkdir -p "$pkg/DEBIAN"
echo 'Source: rdesktop-sdl' >debian/control
deps=$(dpkg-shlibdeps -O -e"$bin")
[[ "$deps" == shlibs:Depends=*libpipewire* ]]
cat >"$pkg/DEBIAN/control" <<CONTROL
Package: rdesktop-sdl
Version: $version
Architecture: $arch
Section: net
Priority: optional
Maintainer: gzivdo <13568002+gzivdo@users.noreply.github.com>
Homepage: https://github.com/gzivdo/rdesktop-sdl
Depends: ${deps#shlibs:Depends=}$extra
Description: Remote Desktop client for Windows over SDL3
 Linux RDP client with Wayland and X11 support, dynamic desktop resizing,
 Unicode clipboard synchronization and PipeWire playback.
CONTROL
file "$bin" | grep -E ', stripped$'
test -f "$pkg$maps/ru"
dpkg-deb --root-owner-group --build "$pkg" "$out/"
