#!/usr/bin/env bash
# The Linux packages of the newest release and of the dev build, downloaded into <dir>/main and <dir>/dev.
#   scripts/packages/fetch.sh <dir>
# Needs gh, signed in (GH_TOKEN).
set -euo pipefail
dest=${1:?}
mkdir -p "$dest/main" "$dest/dev"
assets='.assets[] | select(.name | test("\\.(deb|rpm|pkg\\.tar\\.zst)$"))'
err=$(mktemp)

# <repo> <channel> <API path of a release>; a release that isn't there yet has nothing to give
one() {
  local release
  if ! release=$(gh api "repos/$1/$3" 2>"$err"); then
    grep -q 'HTTP 404' "$err" && return 0
    cat "$err" >&2; exit 1
  fi
  jq -r "$assets"' | "\(.id) \(.name)"' <<<"$release" | while read -r id name; do
    gh api "repos/$1/releases/assets/$id" -H 'Accept: application/octet-stream' > "$dest/$2/$name"
  done
}

repo=${GITHUB_REPOSITORY:-ezp2p/puddle}
gh api "repos/$repo" --jq .name >/dev/null   # a wrong name or no access must not look like "no releases"
one "$repo" main releases/latest            # the newest release that isn't a prerelease
one "$repo" dev releases/tags/dev-build
