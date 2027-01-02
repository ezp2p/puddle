#!/usr/bin/env bash
# Pond's or Levee's programs for macOS or Windows (MSYS2), for the machine this runs on, as one archive. Linux has
# package-server.sh. On macOS the programs use Homebrew's libraries; on Windows the DLLs go in beside them.
#
#   scripts/package-server-native.sh pond|levee <version> <macos-arm64|macos-intel|windows-x64|windows-arm64> [out-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
app=${1:?program} version=${2:?version} platform=${3:?platform}
out=$(mkdir -p "${4:-out}" && cd "${4:-out}" && pwd)
case "$app" in
    pond)  programs="pondd pondctl"; name=pondd ;;
    levee) programs="leveed leveectl"; name=leveed ;;
    *) echo "unknown program: $app" >&2; exit 2 ;;
esac
name=$name-$version-$platform
build=build/$app
args=(-DCMAKE_BUILD_TYPE=Release -DEZP2P_APPS="$app" -DEZP2P_BUILD_TESTS=OFF)
case "$platform" in
    macos-*)
        export MYSQL_DIR; MYSQL_DIR=$(brew --prefix mariadb-connector-c 2>/dev/null || true)
        args+=("-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)" "-DCMAKE_PREFIX_PATH=$(brew --prefix);$MYSQL_DIR") ;;
esac
cmake -S . -B "$build" -G Ninja "${args[@]}"
# shellcheck disable=SC2086
cmake --build "$build" --parallel 4 --target $programs

stage=$(mktemp -d)
mkdir "$stage/$name"
cp "apps/$app/README.md" "apps/$app/$app.yaml.example" LICENSE.txt "$stage/$name/"
case "$platform" in
    macos-*)
        for p in $programs; do cp "$build/apps/$app/$p" "$stage/$name/"; strip "$stage/$name/$p"; codesign --force -s - "$stage/$name/$p"; done
        libs="openssl@3 libyaml yaml-cpp jsoncpp qrencode"
        [ "$app" = pond ] && libs="$libs mariadb-connector-c hiredis"
        printf 'Built for macOS (%s). Install what they use first, with Homebrew:\n\n  brew install %s\n' "${platform#macos-}" "$libs" > "$stage/$name/INSTALL.txt"
        tar -C "$stage" -czf "$out/$name.tar.gz" "$name" ;;
    windows-*)
        for p in $programs; do cp "$build/apps/$app/$p.exe" "$stage/$name/"; done
        prefix=$(cygpath -m "${MINGW_PREFIX:?run this in an MSYS2 shell}")
        while :; do
            added=0
            while read -r dll; do
                [ -e "$stage/$name/$(basename "$dll")" ] && continue
                cp "$dll" "$stage/$name/" && added=1
            done < <(find "$stage/$name" -iname '*.exe' -o -iname '*.dll' | while read -r f; do ntldd "$f" 2>/dev/null; done |
                     awk '{print $3}' | tr '\\' '/' | grep -i "^${prefix}/bin/" | sort -u)
            [ $added = 1 ] || break
        done
        (cd "$stage" && zip -qr "$out/$name.zip" "$name") ;;
    *) echo "unknown platform: $platform" >&2; exit 2 ;;
esac
rm -rf "$stage"
ls -l "$out"
