#!/usr/bin/env bash
# A native package of Puddle (desktop app and puddled) for the distribution this runs on: .deb (Debian), .rpm (Fedora)
# or .pkg.tar.zst (Arch). Run as root in a throwaway container of that distribution; it installs what the build needs.
#   VERSION=0.3.0 scripts/package-linux.sh <out dir>
# VERSION is what scripts/package-version.sh prints.
set -euo pipefail
out=$(mkdir -p "$1" && cd "$1" && pwd)
: "${VERSION:?set VERSION (scripts/package-version.sh)}"
cd "$(dirname "$0")/.."
src=$PWD
version=$VERSION   # os-release has a VERSION of its own
work=$(mktemp -d)
. /etc/os-release
VERSION=$version
case "$ID" in
  debian) . dist/linux/deb.sh ;;
  fedora) . dist/linux/rpm.sh ;;
  arch)   . dist/linux/arch.sh ;;
  *) echo "no package for $ID" >&2; exit 2 ;;
esac
ls -l "$out"
