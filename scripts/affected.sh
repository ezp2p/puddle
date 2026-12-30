#!/usr/bin/env bash
# Which programs a change touches, as a JSON list for the CI matrix. Usage: scripts/affected.sh <base commit>
# This is the whole dependency graph: keep it true to CMakeLists.txt.
set -euo pipefail
all='["puddle","pond","levee","lagoon"]'
base=${1:-}
# no base to compare with (a new branch, a manual run): build everything
git cat-file -e "$base^{commit}" 2>/dev/null || { echo "$all"; exit; }

puddle=0 pond=0 levee=0 lagoon=0
while read -r f; do
  case "$f" in
    libs/*|cmake/*|CMakeLists.txt|scripts/*|.github/*) echo "$all"; exit ;;
    apps/puddle/*) puddle=1 pond=1 levee=1 lagoon=1 ;;   # the others build or test against it
    apps/pond/*)   pond=1 ;;
    apps/levee/*)  levee=1 ;;
    apps/lagoon/*) lagoon=1 ;;
  esac
done < <(git diff --name-only "$base" HEAD)

out=()
for a in puddle pond levee lagoon; do [ "${!a}" = 1 ] && out+=("\"$a\""); done
(IFS=,; echo "[${out[*]:-}]")
