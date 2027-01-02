#!/usr/bin/env bash
# The desktop app for Windows as a folder to zip (in MSYS2's UCRT64 shell): Puddle.exe and puddled.exe, Qt's DLLs, plugins
# and QML (windeployqt), and every other DLL they need from MSYS2 (OpenSSL, Opus, libdatachannel, the C++ runtime, ...).
#   FFMPEG=<build-ffmpeg-windows.sh's install dir> scripts/package-windows.sh <build dir> <out dir>
set -euo pipefail
build=$1 out=$2
cd "$(dirname "$0")/.."
rm -rf "$out"
mkdir -p "$out"
cp "$build/Puddle.exe" "$build/puddled.exe" "$out/"
wdq=$(command -v windeployqt6 || command -v windeployqt-qt6 || ls /ucrt64/share/qt6/bin/windeployqt.exe 2>/dev/null | head -1)
"$wdq" --release --qmldir src/gui/qml --no-translations "$out/Puddle.exe"
# MSYS2's FFmpeg is GPL (x264, x265), and windeployqt has copied it with all it needs. So every DLL that isn't Qt's own
# goes, ours takes FFmpeg's place, and the loop below brings back what is really needed.
ff=$(cd "${FFMPEG:?}" && pwd)
find "$out" -maxdepth 1 -iname '*.dll' ! -iname 'Qt6*' -delete
cp "$ff"/bin/{avcodec,avformat,avutil,swresample,swscale}-*.dll "$out/"
# and everything Qt's plugin takes from those DLLs must be in ours
plugin=$out/multimedia/ffmpegmediaplugin.dll
# (objdump is a Windows program: its lines end in CR LF)
objdump -p "$plugin" | tr -d '\r' | awk '/DLL Name:/{dll=$3; on=0; next} /Member-Name/{on=1; next} NF==0{on=0}
    on && dll ~ /^(avcodec|avformat|avutil|swresample|swscale)-/ {print dll, $NF}' > "$build/ffmpeg-imports.txt"
[ -s "$build/ffmpeg-imports.txt" ]
while read -r dll sym; do
  [ -f "$out/$dll" ] || { echo "Qt wants $dll: build-ffmpeg-windows.sh builds another FFmpeg version" >&2; exit 1; }
  objdump -p "$out/$dll" | tr -d '\r' | awk '/\[Ordinal\/Name Pointer\] Table/{p=1; next} p && NF==0{p=0} p{print $NF}' > "$build/ffmpeg-exports.txt"
  grep -qxF "$sym" "$build/ffmpeg-exports.txt" || { echo "our $dll lacks $sym, which Qt's plugin needs" >&2; exit 1; }
done < "$build/ffmpeg-imports.txt"
# the DLLs windeployqt leaves out: whatever any file here needs from MSYS2, until nothing new is missing
prefix=$(cygpath -m "${MINGW_PREFIX:-/ucrt64}")
while :; do
  added=0
  while read -r dll; do
    [ -e "$out/$(basename "$dll")" ] && continue
    cp "$dll" "$out/" && added=1
  done < <(find "$out" -iname '*.exe' -o -iname '*.dll' | while read -r f; do ntldd "$f" 2>/dev/null; done |
           awk '{print $3}' | tr '\\' '/' | grep -i "^${prefix}/bin/" | sort -u)
  [ $added = 1 ] || break
done
gpl=$(find "$out" -iname '*x264*' -o -iname '*x265*' -o -iname '*xvid*')
[ -z "$gpl" ] || { echo "GPL libraries got in: $gpl" >&2; exit 1; }
scripts/notices.sh windows "$out" "$out/licenses"
ls "$out" | head -50
