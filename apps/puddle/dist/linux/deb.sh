# Debian package (sourced by scripts/package-linux.sh: $src, $work, $out, $VERSION).
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends ca-certificates git g++ cmake ninja-build pkg-config dpkg-dev \
  libssl-dev libyaml-dev libopus-dev libopenh264-dev libwebrtc-audio-processing-dev libsecret-1-dev libqrencode-dev \
  qt6-base-dev qt6-declarative-dev qt6-declarative-dev-tools qt6-multimedia-dev qt6-svg-dev

# Debian has no libdatachannel (calls): built here, and shipped in /usr/lib/puddle
LIBDATACHANNEL=${LIBDATACHANNEL:-v0.24.5}
git clone --depth 1 --branch "$LIBDATACHANNEL" --recurse-submodules --shallow-submodules \
  https://github.com/paullouisageneau/libdatachannel.git "$work/ldc"
cmake -S "$work/ldc" -B "$work/ldc/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNO_EXAMPLES=ON -DNO_TESTS=ON \
  -DNO_WEBSOCKET=ON -DCMAKE_INSTALL_PREFIX="$work/deps" -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$work/ldc/build" --parallel "$(nproc)"
cmake --install "$work/ldc/build"

cmake -S "$src" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
  -DPUDDLE_BUILD_TESTS=OFF -DCMAKE_PREFIX_PATH="$work/deps" -DCMAKE_INSTALL_RPATH='$ORIGIN/../lib/puddle' \
  | tee "$work/configure.log"
grep -q 'calls: with libdatachannel' "$work/configure.log"
cmake --build "$work/build" --parallel "$(nproc)"

root=$work/root
DESTDIR=$root cmake --install "$work/build" --strip
mkdir -p "$root/usr/lib/puddle" "$root/DEBIAN" "$work/debian"
cp -P "$work"/deps/lib/libdatachannel.so.* "$root/usr/lib/puddle/"
"$src/scripts/notices.sh" deb "$root" "$root/usr/share/doc/puddle"
strip --strip-unneeded "$root"/usr/lib/puddle/*

# the libraries it links, as package names; QML modules are loaded at run time, so they are listed by hand
printf 'Source: puddle\n\nPackage: puddle\nArchitecture: any\n' > "$work/debian/control"
libs=$(cd "$work" && dpkg-shlibdeps -O -l"$root/usr/lib/puddle" root/usr/bin/Puddle root/usr/bin/puddled \
  root/usr/lib/puddle/* | sed 's/^shlibs:Depends=//')
qml="qml6-module-qtcore, qml6-module-qtqml, qml6-module-qtqml-models, qml6-module-qtqml-workerscript, qml6-module-qtquick,
 qml6-module-qtquick-controls, qml6-module-qtquick-dialogs, qml6-module-qtquick-effects, qml6-module-qtquick-layouts,
 qml6-module-qtquick-shapes, qml6-module-qtquick-templates, qml6-module-qtquick-window, qml6-module-qtmultimedia,
 qml6-module-qt-labs-folderlistmodel, qml6-module-qt-labs-platform, qt6-svg-plugins"
arch=$(dpkg --print-architecture)
cat > "$root/DEBIAN/control" <<END
Package: puddle
Version: $VERSION
Architecture: $arch
Maintainer: ezp2p <https://github.com/ezp2p/puddle>
Section: net
Priority: optional
Homepage: https://www.ezp2p.org
Depends: $libs, $(echo $qml)
Description: Chat that runs on your own computer
 The Puddle desktop app, and puddled, the same Puddle without a window.
END
dpkg-deb --root-owner-group --build "$root" "$out/puddle-$VERSION-debian$VERSION_ID-$arch.deb"
