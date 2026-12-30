#!/usr/bin/env bash
# The version the Linux packages of this commit carry. A release tag gives itself (0.3.0; 0.3.0-rc.1 as 0.3.0~rc.1).
# Any other commit is a dev build of the release after the newest tag, counted by commits so that each one upgrades the
# last: 0.0.1~dev.186.g0837982. "~" sorts before the release itself. Needs the whole history and the tags.
#   scripts/package-version.sh [tag]
set -euo pipefail
if [ -n "${1:-}" ]; then echo "${1/-/\~}"; exit; fi
last=$(git tag --list '[0-9]*.[0-9]*.[0-9]*' --merged HEAD --sort=-v:refname | grep -v -- - | head -n1 || true)
if [ -n "$last" ]; then next="${last%.*}.$((${last##*.} + 1))"; else next=0.0.1; fi
echo "$next~dev.$(git rev-list --count HEAD).g$(git rev-parse --short=7 HEAD)"
