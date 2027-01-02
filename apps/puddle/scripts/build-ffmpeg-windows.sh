#!/usr/bin/env bash
# The FFmpeg the Windows download carries (in MSYS2's UCRT64 shell), under the LGPL. MSYS2's own package is built with
# x264 and x265, which are GPL, so its DLLs are not shipped: Qt there is built against it, and these take their place.
# No outside libraries, much as in the FFmpeg that Qt ships with its own builds.
#
#   scripts/build-ffmpeg-windows.sh <install dir>
#
# The major version must be the one MSYS2's Qt is built against; package-windows.sh stops if it is not.
set -euo pipefail
version=n9.1
mkdir -p "$1"
prefix=$(cd "$1" && pwd)
work=$(mktemp -d)
git clone --depth 1 --branch "$version" https://github.com/FFmpeg/FFmpeg.git "$work/ffmpeg"
cd "$work/ffmpeg"
# --disable-autodetect keeps other libraries (GPL or not) from being picked up; what is wanted is named
./configure --prefix="$prefix" --enable-shared --disable-static --disable-programs --disable-doc --disable-debug \
  --disable-avdevice --disable-avfilter --disable-autodetect --enable-w32threads --enable-d3d11va --enable-d3d12va \
  --enable-dxva2 --enable-mediafoundation --enable-schannel
grep -q '^#define FFMPEG_LICENSE "LGPL' config.h
make -j"$(nproc)"
make install
echo "$version" > "$prefix/VERSION"
