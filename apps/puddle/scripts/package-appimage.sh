#!/usr/bin/env bash
# The desktop app as one AppImage (Linux): Puddle with its Qt, QML and libraries beside it, run as a single file.
#   scripts/package-appimage.sh <build dir> <out file>
# Needs QMAKE (the Qt it was built with) and downloads linuxdeploy and its Qt plugin into the build dir.
set -euo pipefail
build=$1 out=$2
cd "$(dirname "$0")/.."
root=$PWD
tools=$build/appimage-tools
mkdir -p "$tools"
arch=$(uname -m) # x86_64 or aarch64, as linuxdeploy names them
for t in linuxdeploy linuxdeploy-plugin-qt; do
  [ -x "$tools/$t-$arch.AppImage" ] || { curl -fsSL -o "$tools/$t-$arch.AppImage" "https://github.com/linuxdeploy/$t/releases/download/continuous/$t-$arch.AppImage"; chmod +x "$tools/$t-$arch.AppImage"; }
done
export APPIMAGE_EXTRACT_AND_RUN=1          # no FUSE on the runners
export QML_SOURCES_PATHS=$root/src/gui/qml # which QML modules to bring
export EXTRA_QT_MODULES="svg;multimedia"   # the icons; the camera and video (loaded at run time, so not seen in the binary)
appdir=$build/AppDir
rm -rf "$appdir"
icon=$build/puddle.png
cp src/gui/assets/puddle.png "$icon"
"$tools/linuxdeploy-$arch.AppImage" --appdir "$appdir" -e "$build/Puddle" -d dist/puddle.desktop -i "$icon" --plugin qt
# puddled too, for running it without a window (systemd --user, as in the server download)
install -m755 "$build/puddled" "$appdir/usr/bin/puddled"
OUTPUT=$out "$tools/linuxdeploy-$arch.AppImage" --appdir "$appdir" --output appimage
