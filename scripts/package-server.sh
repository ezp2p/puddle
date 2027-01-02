#!/usr/bin/env bash
# Pond's or Levee's programs for a Linux server, for the machine this runs on (amd64 or arm64), as one .tar.gz. They are
# the ones in the container image: built on Debian 13 by the program's Dockerfile, so they run there with the packages
# its last stage installs.
#
#   scripts/package-server.sh pond|levee <version> <amd64|arm64> [out-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
app=${1:?program} version=${2:?version} arch=${3:?architecture}
out=$(mkdir -p "${4:-out}" && cd "${4:-out}" && pwd)
case "$app" in
    pond)  programs="pondd pondctl"; name=pondd ;;
    levee) programs="leveed leveectl"; name=leveed ;;
    *) echo "unknown program: $app" >&2; exit 2 ;;
esac
name=$name-$version-linux-$arch
stage=$(mktemp -d)
image=ezp2p-build-$app
docker build --target build -t "$image" -f "apps/$app/Dockerfile" .
box=$(docker create "$image")
trap 'docker rm "$box" >/dev/null; rm -rf "$stage"' EXIT
mkdir "$stage/$name"
for p in $programs; do docker cp "$box:/src/build/apps/$app/$p" "$stage/$name/"; done
cp "apps/$app/README.md" "apps/$app/$app.yaml.example" "$stage/$name/"
# what has to be installed, read from the Dockerfile so that the two can't disagree
packages=$(sed -n '/^FROM debian:trixie-slim$/,$p' "apps/$app/Dockerfile" | sed -n 's/.*apt-get install -y --no-install-recommends \(.*\) \\$/\1/p' | head -1)
printf 'Built for Debian 13 (trixie), %s. Install what they use first:\n\n  sudo apt install %s\n' "$arch" "$packages" > "$stage/$name/INSTALL.txt"
tar -C "$stage" -czf "$out/$name.tar.gz" "$name"
echo "$out/$name.tar.gz"
