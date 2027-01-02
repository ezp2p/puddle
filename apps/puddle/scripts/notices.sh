#!/usr/bin/env bash
# The licence notices a download carries: ezp2p's own, and those of everything bundled with it.
#
#   scripts/notices.sh <windows|macos|appimage|deb|server> <what is shipped> <folder for the notices>
#
# windows: the folder to be zipped. macos: Puddle.app, after macdeployqt. appimage: the AppDir, after linuxdeploy.
# deb and server ship little or nothing of others', so <what is shipped> is not read.
# Texts come from the package the file was taken from where there is one, and from dist/licenses for the rest. A file
# whose origin isn't known stops the build, rather than being shipped without its notice.
set -euo pipefail
kind=$1 shipped=$2
mkdir -p "$3"
dest=$(cd "$3" && pwd)
here=$(cd "$(dirname "$0")/.." && pwd)
texts=$here/dist/licenses

cp "$here/../../LICENSE.txt" "$dest/ezp2p-LICENSE.txt"
list=$dest/THIRD-PARTY.txt
cat > "$list" <<END
Puddle is part of ezp2p, under the Mozilla Public License 2.0 (ezp2p-LICENSE.txt).
Its source: https://github.com/ezp2p/puddle

It ships with the software below, which keeps its own licence. The texts are in the files beside this one. Libraries
under the LGPL are separate files that you may replace with your own build of the same interface.

END

add() { printf '%s\n' "$*" >> "$list"; }
text() { for t in "$@"; do cp "$texts/$t.txt" "$dest/"; done; }

datachannel() { # built from source by us, with what it builds in
  add "libdatachannel (MPL 2.0, ezp2p-LICENSE.txt is the same text) https://github.com/paullouisageneau/libdatachannel"
  add "  libjuice (MPL 2.0) https://github.com/paullouisageneau/libjuice"
  add "  libsrtp (BSD 3-Clause) https://github.com/cisco/libsrtp"
  add "  usrsctp (BSD 3-Clause) https://github.com/sctplab/usrsctp"
  add "  plog (MIT) https://github.com/SergiusTheBest/plog"
  add "  JSON for Modern C++ (MIT) https://github.com/nlohmann/json"
  text libjuice libsrtp usrsctp plog nlohmann-json
}

gui() { # what every desktop build has
  cp "$here/src/gui/assets/icons/tabler/LICENSE" "$dest/tabler-icons.txt"
  add "Tabler Icons (MIT, tabler-icons.txt) https://tabler.io/icons"
}

qt() { # $1: version
  add "Qt $1 (LGPL 3.0) https://download.qt.io/official_releases/qt/"
  add "  Qt itself includes third-party code: https://doc.qt.io/qt-6/licenses-used-in-qt.html"
  text LGPL-3.0 GPL-3.0
}

ffmpeg() { # $1: version, $2: where its source is
  add "FFmpeg $1 (LGPL 2.1 or later, LGPL-2.1.txt) $2"
  text LGPL-2.1
}

case "$kind" in
windows)
  prefix=${MINGW_PREFIX:-/ucrt64}
  gui
  qt "$(pacman -Q "${MINGW_PACKAGE_PREFIX:-mingw-w64-ucrt-x86_64}-qt6-base" | awk '{print $2}')"
  datachannel
  ffmpeg "$(cat "${FFMPEG:?}/VERSION")" "https://github.com/FFmpeg/FFmpeg/tree/$(cat "$FFMPEG/VERSION") (built unmodified by scripts/build-ffmpeg-windows.sh)"
  index=$(mktemp)
  find "$prefix/bin" "$prefix/share/qt6/plugins" "$prefix/share/qt6/qml" -iname '*.dll' > "$index"
  owned=()
  while read -r f; do
    name=$(basename "$f")
    case "$name" in
      Puddle.exe|puddled.exe|libdatachannel.dll|avcodec-*|avformat-*|avutil-*|swresample-*|swscale-*) continue ;;
    esac
    from=$(grep -i -m1 "/${name//./\\.}\$" "$index") || { echo "notices: where is $name from?" >&2; exit 1; }
    owned+=("$from")
  done < <(find "$shipped" -iname '*.dll' -o -iname '*.exe')
  rm "$index"
  pacman -Qoq "${owned[@]}" | sort -u | while read -r pkg; do
    info=$(LC_ALL=C pacman -Qi "$pkg")
    field() { sed -n "s/^$1 *: //p" <<<"$info" | head -1; }
    add "${pkg#mingw-w64-ucrt-x86_64-} $(field Version) ($(field Licenses)) $(field URL)"
    pacman -Qlq "$pkg" | grep '/share/licenses/.*[^/]$' | while read -r l; do
      cp "$l" "$dest/${pkg#mingw-w64-ucrt-x86_64-}-$(basename "$l")"
    done || true
  done
  text GPL-2.0 GPL-3.0 LGPL-2.1 LGPL-3.0 Apache-2.0 # what those packages name without carrying the text
  ;;
macos)
  cellar=$(brew --prefix)/Cellar
  gui
  qt "$("${QT_ROOT_DIR:-$(brew --prefix qt)}/bin/qmake" -query QT_VERSION)"
  datachannel
  formulae=
  while read -r f; do
    name=$(basename "$f")
    case "$name" in
      libdatachannel*) continue ;;
      libav*|libsw*) # Qt's own builds bring FFmpeg along (Intel)
        grep -q '^FFmpeg' "$list" || ffmpeg "(as built by Qt)" "https://download.qt.io/official_releases/QtMultimedia/ffmpeg/"
        continue ;;
    esac
    found=$(find "$cellar" -name "$name" | head -1)
    [ -n "$found" ] || { echo "notices: where is $name from?" >&2; exit 1; }
    found=${found#"$cellar"/}
    formulae+="$(cut -d/ -f1,2 <<<"$found")"$'\n'
  done < <(find "$shipped/Contents/Frameworks" -name '*.dylib')
  printf '%s' "$formulae" | sort -u | while IFS=/ read -r formula version; do
    licence=$(brew info --json=v2 "$formula" | python3 -c 'import json,sys; print(json.load(sys.stdin)["formulae"][0]["license"] or "see its files")')
    add "$formula $version ($licence) https://formulae.brew.sh/formula/$formula"
    find "$cellar/$formula/$version" -maxdepth 3 -type f \
      \( -iname 'LICEN[CS]E*' -o -iname 'COPYING*' -o -iname 'COPYRIGHT*' -o -iname 'NOTICE*' \) | while read -r l; do
      cp -f "$l" "$dest/$formula-$(basename "$l")"
    done
  done
  text GPL-2.0 GPL-3.0 LGPL-2.1 LGPL-3.0 Apache-2.0
  ;;
appimage)
  gui
  qt "$("${QMAKE:?}" -query QT_VERSION)"
  ffmpeg "(as built by Qt)" "https://download.qt.io/official_releases/QtMultimedia/ffmpeg/"
  datachannel
  # linuxdeploy has put each system library's copyright file in usr/share/doc/<package>
  for c in "$shipped"/usr/share/doc/*/copyright; do
    pkg=$(basename "$(dirname "$c")")
    version=$(dpkg-query -W -f='${Version}' "$pkg" 2>/dev/null || true)
    add "$pkg $version (usr/share/doc/$pkg/copyright) https://packages.ubuntu.com/source/$pkg"
  done
  text GPL-2.0 GPL-3.0 LGPL-2.1 LGPL-3.0 Apache-2.0 # the copyright files point at these
  ;;
deb) # the system provides the rest
  gui
  datachannel
  ;;
server)
  add "OpenSSL, built into puddled (Apache 2.0, Apache-2.0.txt) https://www.openssl.org/source/"
  text Apache-2.0
  ;;
*)
  echo "notices: no kind $kind" >&2
  exit 2
  ;;
esac
